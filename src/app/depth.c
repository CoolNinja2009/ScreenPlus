/* "Make wallpaper cooler" (Customise page, or the "interactive images" setting): turns an image or video
 * wallpaper into an interactive depth wallpaper that follows the mouse. One job at a time, on a worker thread:
 *   1. Only because the user asked, it downloads what the feature needs into <data>\depth and keeps it: the
 *      DirectML build of ONNX Runtime (from its official NuGet package; onnxruntime.dll is unpacked with
 *      Windows' own tar.exe) and the chosen depth model (k_models: Depth Anything 2 and 3, Small to Large, the
 *      unquantized onnx-community exports on Hugging Face). All pinned by size and SHA-256; nothing is bundled.
 *   2. It runs `ScreenPlus.exe --depth` (depth_infer.c) on the picture, or on every frame of the video (it
 *      writes depth.bin and posts its progress here): GPU first, CPU as the fallback, and a retry on the CPU
 *      if the child process dies (a driver fault must not take the tray app down).
 *   3. It writes <data>\depth\<id>\: the page (resources/depth.html), its Lively properties, the picture or
 *      video (hard-linked, or copied) and the depth, the last two named after the model. The entry is then
 *      converted in place into a plain web wallpaper (WP_HTML + WPFLAG_DEPTH, `thumb` = the original file,
 *      which also lets it go back), so everything else is the existing machinery: the engine's WebView2
 *      renderer, mouse forwarding, Customise properties (depth strength, auto move), grading.
 * SHARP is the exception to step 1: nothing of it ships, and its fp16 export (SHARP_HF) downloads only after the user
 * accepts Apple's licence (licence.txt in its folder). Or the user picks an ONNX
 * export they got themselves (depth_choose_model; the path waits in models\sharp\path.txt, and any .onnx put in that
 * folder works too). keep_user_model then brings it and the weights its graph names into that folder, so it stays when
 * the original moves or goes: hard links, which cost no space, else a copy. Over 2 GB an export is a graph plus a weights file (x.onnx + x.onnx.data):
 * they keep their names, because the graph names its weights file and ONNX Runtime looks beside it. The child writes 3D Gaussians and the page is resources/splat.html. Pictures only.
 * The engine and the library never wait for any of it: the plain wallpaper keeps showing until the page is ready.
 * depth_estimate() rates each model for this PC (from what the child measured here, else from the GPU's memory
 * and the CPU's threads) for the model list on the Customise page. */
#include "app.h"
#include "../ui/ui.h"
#include "../common/util.h"
#include "../common/log.h"
#include "../common/paths.h"
#include "../common/webfetch.h"
#include "../common/json.h"
#include "../renderer/renderer.h"
#include "../renderer/html/wallpaper_api.h"
#include "../../resources/resource.h"
#ifdef _WIN32
#include <dxgi.h>
#endif
#ifdef _WIN32
#include <shobjidl.h>
#else
#include <unistd.h>
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
/* NuGet's CPU package carries the macOS arm64 build (GitHub's release assets 404 now and then); only the dylib is unpacked */
#define ORT_FILE     L"libonnxruntime.dylib"
#define ORT_URL      L"https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/1.24.4/microsoft.ml.onnxruntime.1.24.4.nupkg"
#define ORT_PKG_SIZE ((int64_t)125194303)
#define ORT_PKG_SHA  "4b978d5065b85e7004b6c6f60ca494bd978fbe6836cbf0a0b52d82b61ab99638"
#define ORT_DLL_SIZE ((int64_t)35451632)
#define ORT_DLL_SHA  "0db33e160224e480c17932799d1dfaea59853b8e722b57bf61932c87e03586f0"
#elif !defined(_WIN32)
#define ORT_FILE     L"libonnxruntime.so.1.24.4"
/* The same CPU package as macOS: its linux-x64 .so is byte for byte GitHub's release build (that repo went 404) */
#define ORT_URL      L"https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/1.24.4/microsoft.ml.onnxruntime.1.24.4.nupkg"
#define ORT_PKG_SIZE ((int64_t)125194303)
#define ORT_PKG_SHA  "4b978d5065b85e7004b6c6f60ca494bd978fbe6836cbf0a0b52d82b61ab99638"
#define ORT_DLL_SIZE ((int64_t)22159232)
#define ORT_DLL_SHA  "d132535d051344ff5c64c9c200004150559049a81ed330eb4422c1962fb6b7e4"
#else
#define ORT_FILE     L"onnxruntime.dll"
#define ORT_URL      L"https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime.directml/1.24.4/microsoft.ml.onnxruntime.directml.1.24.4.nupkg"
#define ORT_PKG_SIZE ((int64_t)12458649)
#define ORT_PKG_SHA  "57e9f11b73437bef7a309496135d4c1f96b1a8e9ddba60013fa27bfc1d788681"
#define ORT_DLL_SIZE ((int64_t)17328152)
#define ORT_DLL_SHA  "e7eedec6a6f26dc39dc948276a75ef6d2bee3fff944d874ceed0bbd3b97bff40"
#endif
#define HF           L"https://huggingface.co/onnx-community/"
/* Motion regions (depth_infer.c's segment_picture): UperNet + ConvNeXt-Tiny for ADE20K (openmmlab, MIT), an
 * unmodified FP32 ONNX export. Not SegFormer: NVIDIA's weights are non-commercial (see SHARP). Pictures only;
 * downloaded with the depth model the first time a picture is made cooler. */
#define SEG_URL      L"https://huggingface.co/JElvis/upernet-convnext-tiny-ade-onnx/resolve/main/model.onnx"
#define SEG_SIZE     ((int64_t)238434293)
#define SEG_SHA      "fea729ab6c5d338bc79ad3d986b073e6faa12c97255eafd78a1f7145326e534e"
#define UPS_URL      L"https://huggingface.co/Heliosoph/realesrgan-onnx/resolve/main/realesr-general-x4v3.onnx"
#define UPS_SIZE     ((int64_t)4871181)
#define UPS_SHA      "09b757accd747d7e423c1d352b3e8f23e77cc5742d04bae958d4eb8082b76fa4"
/* The Store's adult filter models (adult_filter.c, depth_infer.c's adult_infer_main): the user picks one in the model
 * manager (setting adult_model). Each is pinned (URL at a commit, size, SHA-256) and scored 1 - P(class 0, safe).
 *   - screenplusfilter (default): an EfficientNet-B2 distilled from Freepik's EVA-02 and three explicit-only detectors,
 *     with hand labels where they disagreed (scripts/distil); the user's own public repo. FP16, ~16 ms a picture on the
 *     CPU; 0.02 catches every hand-checked adult picture in its val set.
 *   - Freepik EVA-02 (MIT): the teacher, FP32 (int8 drifted); 0.12 is Freepik's "low or worse" cut.
 *   - AdamCodd ViT (Apache-2.0): int8, what 2.9.0 shipped, at its 0.35.
 *   - Falconsai ViT (Apache-2.0, onnx-community's export): int8, 224 px, at 0.5. */
static const AdultModel k_adultModels[] = {
    { L"screenplusfilter", L"ScreenPlus Filter", L"Light and accurate, made for Screen+", L"adult",
      L"https://huggingface.co/Cool2009/screenplusfilter/resolve/8d9b1372793e6d68790d22d9a7b1558e6a444d65/screenplusfilter.onnx",
      15455453, "09c38aecf955d458b622683beab28497e623622ecc4fccde53a1987653d224c8", 448, 1, 4, 0.02f },
    { L"eva02", L"Freepik EVA-02 Filter", L"Large and thorough, slower", L"adult-eva02",
      L"https://huggingface.co/Cool2009/nsfw-image-detector-onnx/resolve/d15f76a91137a619c6d8578097a748a0759a02bd/model.onnx",
      358176008, "8cd4ea30f9b38a89110f855d9adc708b25e039ed19a4445cb734d5335280bed2", 448, 1, 4, 0.12f },
    { L"adamcodd-vit", L"AdamCodd ViT Filter", L"General-purpose detector", L"adult-adamcodd",
      L"https://huggingface.co/AdamCodd/vit-base-nsfw-detector/resolve/8587de998f441aac03fdd57a85d2e4cb808c7d64/onnx/model_quantized.onnx",
      88500985, "432763a6899ebc418c55f784b98f90565e5fc694c778d2ffcb0294b12f6a7404", 384, 0, 2, 0.35f },
    { L"falconsai-vit", L"Falconsai ViT Filter", L"Small input, quickest of the ViTs", L"adult-falconsai",
      L"https://huggingface.co/onnx-community/nsfw_image_detection-ONNX/resolve/1ceb3c7fe1e9f3f2507e6df577437f23a9149fd5/onnx/model_quantized.onnx",
      87333629, "d9afb1e057104e6cc8616d174f0f6a8b8b0389c839eea7d5efa4bdf1a77efd27", 224, 0, 2, 0.5f },
};
#define INFER_MS     (15 * 60 * 1000)          /* a picture */
#define VIDEO_MS     (6 * 60 * 60 * 1000)      /* a whole video on a slow machine */

/* Depth Anything 2 Small stays first: the default, and the one 1.6 installed as depth\model.onnx. */
static const DepthModel k_models[] = {
    { L"da2-small", L"Depth Anything 2 Small", L"Quick and light. Good for most pictures.",
      HF L"depth-anything-v2-small/resolve/main/onnx/model.onnx", NULL, 99060839, 0,
      "afb6a5c28f3b6bf1618c6e43f02073ef9dfdc70e937502d51603e57b0a1df10c", NULL, 0, 518, 1.0f, 0.6f },
    { L"da2-base", L"Depth Anything 2 Base", L"Sharper edges and finer detail.",
      HF L"depth-anything-v2-base/resolve/main/onnx/model.onnx", NULL, 388917010, 0,
      "dab40f67d5ead5e0ed52acfae41a717a708b02bc57f6cb761c5de828f26a7289", NULL, 0, 518, 3.6f, 1.5f },
    { L"da2-large", L"Depth Anything 2 Large", L"The most detailed V2. Wants a strong GPU.",
      HF L"depth-anything-v2-large/resolve/main/onnx/model.onnx", NULL, 1336922232, 0,
      "a93aa89b5e92e30e0afbe0f7c3ec692b35cfca791ae9004a190fb0ca2010e905", NULL, 0, 518, 12.0f, 4.0f },
    { L"da3-small", L"Depth Anything 3 Small", L"Newer and steadier. The pick for videos.",
      HF L"depth-anything-v3-small/resolve/main/onnx/model.onnx", HF L"depth-anything-v3-small/resolve/main/onnx/model.onnx_data",
      640691, 104702464, "396008798244a074297fd88e450433b1357fc687f534939375c804ded86e7b2a",
      "802bb24741e67f5bb2b369fc64d40afe11439cc895d676d658d65cfb75c9860f", 1, 504, 1.1f, 0.7f },
    { L"da3-base", L"Depth Anything 3 Base", L"Real depth with clean, solid shapes.",
      HF L"depth-anything-v3-base/resolve/main/onnx/model.onnx", HF L"depth-anything-v3-base/resolve/main/onnx/model.onnx_data",
      646912, 412068352, "d9e7775d8b0340ce9416cfdb4356651ef72abab75eb1485f0aeefa352d78255c",
      "09de4dcff3fefe48b04fedbf146151f3339e6115416a72bf9b36dee3aafd03bd", 1, 504, 3.8f, 1.6f },
    { L"da3-large", L"Depth Anything 3 Large", L"The most accurate. The heavyweight.",
      HF L"depth-anything-v3-large/resolve/main/onnx/model.onnx", HF L"depth-anything-v3-large/resolve/main/onnx/model.onnx_data",
      1093118, 1381741568, "2c02d70b301b4b51c357e7f04c371e27b5d4a5520a0ef11b8c657627e86b4a7e",
      "3aee647d45b208cbff14f4a738737a4bd9f9e5fbce2c48e7a6db311ea807060c", 1, 504, 12.5f, 4.5f },
    { L"sharp", L"SHARP", L"For low-detail pictures (birds, branches), not landscapes.",
      SHARP_HF L"resolve/main/fp16/model.onnx", SHARP_HF L"resolve/main/fp16/model.onnx.data", 3986358, 1307855232,
      "e216795d4f2d7d58f5bf5d62a2b9a6c42e5e48b3c8269e19b33f9ffef5f5b92e",
      "107feeade4813169b0790b4195c4953523f9f7273120cd47755f6f1851a52ee2", 0, 1536, 60.0f, 8.0f, 1, 1 },
};

/* Properties of the generated page (Lively format, so Customise shows them like any package's). */
static const char k_props[] =
    "{\"strength\":{\"type\":\"slider\",\"text\":\"Depth strength\",\"min\":0,\"max\":100,\"step\":1,\"value\":40},"
    "\"autoMove\":{\"type\":\"checkbox\",\"text\":\"Auto move\",\"value\":false},"
    "\"autoSpeed\":{\"type\":\"slider\",\"text\":\"Auto move speed\",\"min\":10,\"max\":300,\"step\":10,\"value\":100},"
    "\"motion\":{\"type\":\"checkbox\",\"text\":\"Motion (sky, water, plants)\",\"value\":true},"
    "\"motionSpeed\":{\"type\":\"slider\",\"text\":\"Motion speed\",\"min\":10,\"max\":300,\"step\":10,\"value\":100},"
    "\"wind\":{\"type\":\"slider\",\"text\":\"Wind direction\",\"min\":-100,\"max\":100,\"step\":10,\"value\":60}}";
static const char k_splatProps[] =
    "{\"strength\":{\"type\":\"slider\",\"text\":\"Depth strength\",\"min\":0,\"max\":100,\"step\":1,\"value\":40},"
    "\"autoMove\":{\"type\":\"checkbox\",\"text\":\"Auto move\",\"value\":false},"
    "\"autoSpeed\":{\"type\":\"slider\",\"text\":\"Auto move speed\",\"min\":10,\"max\":300,\"step\":10,\"value\":100},"
    "\"quality\":{\"type\":\"slider\",\"text\":\"Quality\",\"min\":50,\"max\":100,\"step\":5,\"value\":100},"
    "\"detail\":{\"type\":\"slider\",\"text\":\"Detail\",\"min\":0,\"max\":200,\"step\":10,\"value\":100},"
    "\"fullRes\":{\"type\":\"checkbox\",\"text\":\"Full-res colour\",\"value\":true},"
    "\"fps\":{\"type\":\"slider\",\"text\":\"Frame rate\",\"min\":30,\"max\":120,\"step\":10,\"value\":60}}";

typedef struct DepthJob {
    wchar_t id[SP_ID_LEN];          /* wallpaper to convert; empty: only fetch the files */
    wchar_t source[SP_MAX_PATH];    /* its picture or video */
    int     model;                  /* k_models */
    int     fetchKind;              /* 0: depth model, 1: motion model, 2: upscale model, 3: upscaled video or picture, 4: adult filter */
    int     video;
    int     upW, upH;               /* fetchKind 3, a picture: the display it has to cover */
    wchar_t dir[SP_MAX_PATH];       /* <data>\depth\<id> */
    HANDLE  cancel;                 /* manual-reset event */
    double  lastPost;
    int     autoStart;              /* started by the setting rather than a button: quiet when it works */
    wchar_t outFile[SP_MAX_PATH];   /* depth_make_file: the depth map goes here, no wallpaper is converted */
    int     ok;
    wchar_t error[300];
} DepthJob;

static SRWLOCK    g_lock = SRWLOCK_INIT;
static DepthState g_state = { 0, -1 };
static DepthJob  *g_job;            /* running job; freed on the shell thread when it ends */
static HANDLE     g_thread;
static int        g_gen = 1;        /* bumped when a job ends: the cached measurements and model names are re-read */

static void depth_root(wchar_t *out, size_t cap) { path_join(out, cap, paths_root(), L"depth"); }

static void in_depth(wchar_t *out, size_t cap, const wchar_t *rel)
{
    wchar_t d[SP_MAX_PATH];
    depth_root(d, SP_COUNTOF(d));
    path_join(out, cap, d, rel);
}

static int cancelled(DepthJob *j) { return WaitForSingleObject(j->cancel, 0) == WAIT_OBJECT_0; }

static void set_status(int percent, const wchar_t *text)
{
    AcquireSRWLockExclusive(&g_lock);
    g_state.percent = percent;
    str_copy(g_state.text, SP_COUNTOF(g_state.text), text);
    ReleaseSRWLockExclusive(&g_lock);
    PostMessageW(g_app.shellWnd, WM_SP_DEPTH, 0, 0);
}

static void fail(DepthJob *j, const wchar_t *why)
{
    str_copy(j->error, SP_COUNTOF(j->error), cancelled(j) ? L"Cancelled." : why);
}

/* ---------------------------------------------------------------- files and processes */

/* Size matches and, when sha is given, so does the SHA-256. The window asks on every frame (Settings' model rows,
 * Customise's Upscaling), and hashing a model of tens or hundreds of MB each time made those pages crawl, so a file
 * that passed is remembered until its size or time changes. */
static BOOL file_is(const wchar_t *path, int64_t size, const char *sha)
{
    static struct { wchar_t path[SP_MAX_PATH]; FILETIME time; int64_t size; } ok[16];
    static unsigned next;
    static SRWLOCK lock = SRWLOCK_INIT;            /* the window and the depth worker */
    WIN32_FILE_ATTRIBUTE_DATA a;
    char hex[65];
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return FALSE;
    if ((int64_t)(((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow) != size) return FALSE;
    if (!sha) return TRUE;
    BOOL known = FALSE;
    AcquireSRWLockShared(&lock);
    for (unsigned i = 0; i < SP_COUNTOF(ok) && !known; i++)
        known = ok[i].size == size && !memcmp(&ok[i].time, &a.ftLastWriteTime, sizeof a.ftLastWriteTime) &&
                str_ieq(ok[i].path, path);
    ReleaseSRWLockShared(&lock);
    if (known) return TRUE;
    if (!file_sha256(path, hex) || strcmp(hex, sha) != 0) return FALSE;
    AcquireSRWLockExclusive(&lock);
    unsigned i = next++ % SP_COUNTOF(ok);
    str_copy(ok[i].path, SP_COUNTOF(ok[i].path), path);
    ok[i].time = a.ftLastWriteTime;
    ok[i].size = size;
    ReleaseSRWLockExclusive(&lock);
    return TRUE;
}

static BOOL write_file(const wchar_t *path, const void *data, size_t n)
{
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD w = 0;
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    BOOL ok = WriteFile(f, data, (DWORD)n, &w, NULL) && w == n;
    CloseHandle(f);
    return ok;
}

/* Runs a command hidden at below-normal priority; FALSE when it could not start, ran out of time or was
 * cancelled (the process is then killed). */
static BOOL run_hidden(DepthJob *j, wchar_t *cmd, DWORD timeoutMs, DWORD *code)
{
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    *code = (DWORD)-1;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, NULL, NULL, &si, &pi)) {
        LOGE(L"depth: could not start %ls (error %lu)", cmd, GetLastError());
        return FALSE;
    }
    CloseHandle(pi.hThread);
    HANDLE h[2] = { pi.hProcess, j->cancel };
    DWORD w = WaitForMultipleObjects(2, h, FALSE, timeoutMs);
    if (w != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    GetExitCodeProcess(pi.hProcess, code);
    CloseHandle(pi.hProcess);
    return w == WAIT_OBJECT_0;
}

/* ---------------------------------------------------------------- downloads */

typedef struct Dl { DepthJob *j; const wchar_t *what; } Dl;

static int dl_progress(void *c, int64_t done, int64_t total)
{
    Dl *d = (Dl *)c;
    double now = time_ms();
    if (cancelled(d->j)) return 0;
    if (now - d->j->lastPost < 200.0) return 1;               /* a few repaints a second at most */
    d->j->lastPost = now;
    wchar_t text[SP_COUNTOF(g_state.text)];
    int pct = total > 0 ? (int)SP_MIN(100, done * 100 / total) : -1;
    if (pct >= 0) str_printf(text, SP_COUNTOF(text), L"%ls… %d%%  ·  %.1f of %.1f MB", d->what, pct, done / 1048576.0, total / 1048576.0);
    else str_printf(text, SP_COUNTOF(text), L"%ls… %.1f MB", d->what, done / 1048576.0);
    set_status(pct, text);
    return 1;
}

/* Pinned download: nothing is kept (or later loaded) that isn't the published file. */
static BOOL download(DepthJob *j, const wchar_t *what, const wchar_t *url, int64_t size, const char *sha, const wchar_t *dest)
{
    wchar_t part[SP_MAX_PATH], why[SP_ERR_LEN] = L"", src[SP_MAX_PATH];
    char hex[65] = "";
    Dl d = { j, what };
    BOOL ok = FALSE;
    str_printf(part, SP_COUNTOF(part), L"%ls.download", dest);
    for (int n = 0; !ok && !cancelled(j) && pinned_url(url, sha, n, src, SP_COUNTOF(src)); n++) {   /* official, then mirrors */
        wchar_t w[SP_ERR_LEN];
        HttpGet *g = http_open(src, 0, w, SP_COUNTOF(w));
        ok = g && http_status(g) == 200;
        if (g && !ok) str_printf(w, SP_COUNTOF(w), L"the server answered HTTP %d", http_status(g));
        if (ok) ok = http_save(g, part, size, dl_progress, &d, hex, w, SP_COUNTOF(w));
        http_close(g);
        if (ok && strcmp(hex, sha) != 0) {
            str_copy(w, SP_COUNTOF(w), L"the file did not match its published SHA-256 checksum");
            ok = FALSE;
        }
        if (!ok) LOGW(L"depth: %ls: %ls", src, w);
        if (!n) str_copy(why, SP_COUNTOF(why), w);
    }
    if (ok && !MoveFileExW(part, dest, MOVEFILE_REPLACE_EXISTING)) {
        str_printf(why, SP_COUNTOF(why), L"it could not be saved (error %lu)", GetLastError());
        ok = FALSE;
    }
    if (!ok) {
        DeleteFileW(part);
        wchar_t msg[SP_COUNTOF(j->error)];
        str_printf(msg, SP_COUNTOF(msg), L"Could not download %ls: %ls", what, why);
        fail(j, msg);
    }
    return ok;
}

/* ---------------------------------------------------------------- models */

int depth_model_count(void) { return (int)SP_COUNTOF(k_models); }

const DepthModel *depth_model(int i) { return &k_models[i >= 0 && i < (int)SP_COUNTOF(k_models) ? i : 0]; }

int depth_model_find(const wchar_t *key)
{
    for (int i = 0; i < (int)SP_COUNTOF(k_models); i++) if (key && str_ieq(key, k_models[i].key)) return i;
    return -1;
}

static int chosen_model(void) { return SP_MAX(0, depth_model_find(g_app.cfg.s.depthModel)); }

void depth_model_dir(int i, wchar_t *out, size_t cap)
{
    wchar_t rel[64];
    if (i <= 0) { depth_root(out, cap); return; }           /* 1.6's place for the default model */
    str_printf(rel, SP_COUNTOF(rel), L"models\\%ls", depth_model(i)->key);
    in_depth(out, cap, rel);
}

/* The file a user model was chosen from, kept in its folder: the weights beside it stay where they are. */
static BOOL user_model_path(int i, wchar_t *out, size_t cap)
{
    wchar_t d[SP_MAX_PATH], p[SP_MAX_PATH];
    char text[3 * SP_MAX_PATH];
    DWORD n = 0;
    depth_model_dir(i, d, SP_COUNTOF(d));
    path_join(p, SP_COUNTOF(p), d, L"path.txt");
    HANDLE f = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    BOOL ok = ReadFile(f, text, sizeof text - 1, &n, NULL) && n > 0;
    CloseHandle(f);
    if (!ok) return FALSE;
    text[n] = 0;
    return MultiByteToWideChar(CP_UTF8, 0, text, -1, out, (int)cap) > 0;
}

void depth_model_file(int i, wchar_t *out, size_t cap)
{
    wchar_t d[SP_MAX_PATH];
    if (depth_model(i)->user && user_model_path(i, out, cap) && file_exists(out)) return;
    depth_model_dir(i, d, SP_COUNTOF(d));
    if (depth_model(i)->user) {                    /* files put in its folder, whatever they are called */
        wchar_t pat[SP_MAX_PATH];
        WIN32_FIND_DATAW fd;
        path_join(pat, SP_COUNTOF(pat), d, L"*.onnx");
        HANDLE h = FindFirstFileW(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            FindClose(h);
            path_join(out, cap, d, fd.cFileName);
            return;
        }
    }
    path_join(out, cap, d, L"model.onnx");
}

/* ONNX Runtime finds the weights next to the graph under the name the export gave them (the URL's last part). */
static void model_data_file(int i, wchar_t *out, size_t cap)
{
    wchar_t d[SP_MAX_PATH];
    const wchar_t *u = depth_model(i)->dataUrl, *leaf = u ? wcsrchr(u, L'/') : NULL;
    depth_model_dir(i, d, SP_COUNTOF(d));
    path_join(out, cap, d, leaf ? leaf + 1 : L"model.onnx_data");
}

static void licence_file(int i, wchar_t *out, size_t cap)
{
    wchar_t d[SP_MAX_PATH];
    depth_model_dir(i, d, SP_COUNTOF(d));
    path_join(out, cap, d, L"licence.txt");
}

BOOL depth_model_accepted(int i)
{
    wchar_t f[SP_MAX_PATH];
    if (!depth_model(i)->user || !depth_model(i)->url) return FALSE;
    licence_file(i, f, SP_COUNTOF(f));
    return file_exists(f);
}

void depth_model_accept(int i)
{
    wchar_t d[SP_MAX_PATH], f[SP_MAX_PATH];
    if (!depth_model(i)->user || !depth_model(i)->url) return;
    depth_model_dir(i, d, SP_COUNTOF(d));
    dir_create_recursive(d);
    licence_file(i, f, SP_COUNTOF(f));
    static const char text[] = "Accepted: Apple Machine Learning Research Model License Agreement\n";
    write_file(f, text, sizeof text - 1);
}

BOOL depth_model_ready(int i)
{
    const DepthModel *m = depth_model(i);
    wchar_t f[SP_MAX_PATH];
    depth_model_file(i, f, SP_COUNTOF(f));
    if (m->user) return file_exists(f);
    if (!file_is(f, m->size, NULL)) return FALSE;
    if (!m->dataUrl) return TRUE;
    model_data_file(i, f, SP_COUNTOF(f));
    return file_is(f, m->dataSize, NULL);
}

/* The weights files a graph names, from the graph itself: an export can use one or hundreds, called anything. Each
 * external tensor holds a protobuf entry key "location", value the file. Plain names only; the array has room for one
 * more. Returns how many, -1: a name that isn't a plain file, or no memory. A graph over 256 MB holds its own weights. */
static int weight_files(const wchar_t *onnx, wchar_t (**out)[MAX_PATH])
{
    static const char key[] = "\x0a\x08location\x12";
    const size_t klen = sizeof key - 1;
    wchar_t (*list)[MAX_PATH] = (wchar_t (*)[MAX_PATH])malloc(sizeof *list);
    int n = 0, cap = 1, rc = -1;
    DWORD got = 0;
    LARGE_INTEGER sz = { 0 };
    uint8_t *b = NULL;
    HANDLE f = CreateFileW(onnx, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    *out = NULL;
    if (!list) goto done;
    if (f == INVALID_HANDLE_VALUE || !GetFileSizeEx(f, &sz) || sz.QuadPart > 256 * 1024 * 1024 || sz.QuadPart < (LONGLONG)klen) {
        rc = 0;
        goto done;
    }
    if (!(b = (uint8_t *)malloc((size_t)sz.QuadPart)) || !ReadFile(f, b, (DWORD)sz.QuadPart, &got, NULL) || got != (DWORD)sz.QuadPart) goto done;
    for (size_t i = 0; i + klen < got; i++) {
        if (b[i] != 0x0a || memcmp(b + i, key, klen) != 0) continue;
        size_t p = i + klen, len = 0;
        int shift = 0;
        while (p < got && shift < 28) {
            uint8_t c = b[p++];
            len |= (size_t)(c & 127) << shift;
            shift += 7;
            if (c < 128) break;
        }
        wchar_t name[MAX_PATH];
        if (!len || len >= MAX_PATH || p + len > got) goto done;
        int w = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)b + p, (int)len, name, MAX_PATH - 1);
        if (w <= 0) goto done;
        name[w] = 0;
        if (wcspbrk(name, L"/\\:") || wcscmp(name, L"..") == 0) goto done;
        int seen = 0;
        for (int k = n - 1; k >= 0 && !seen; k--) seen = str_ieq(list[k], name);
        if (seen) continue;
        if (n + 1 >= cap) {
            void *more = realloc(list, (size_t)(cap *= 2) * sizeof *list);
            if (!more) goto done;
            list = (wchar_t (*)[MAX_PATH])more;
        }
        str_copy(list[n++], MAX_PATH, name);
    }
    rc = n;
done:
    free(b);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (rc < 0) free(list);
    else *out = list;
    return rc;
}

/* FALSE: a weights file its graph names isn't beside it, or a graph too small to hold SHARP's weights names none. */
BOOL depth_model_has_weights(const wchar_t *onnx)
{
    wchar_t (*list)[MAX_PATH] = NULL, dir[SP_MAX_PATH], f[SP_MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA a;
    int n = weight_files(onnx, &list);
    BOOL ok = TRUE;
    if (n < 0) return TRUE;                        /* ONNX Runtime will say */
    path_dirname(dir, SP_COUNTOF(dir), onnx);
    for (int k = 0; k < n && ok; k++) {
        path_join(f, SP_COUNTOF(f), dir, list[k]);
        ok = file_exists(f);
    }
    free(list);
    if (n == 0) ok = GetFileAttributesExW(onnx, GetFileExInfoStandard, &a) && (a.nFileSizeHigh || a.nFileSizeLow > 100u * 1024 * 1024);
    return ok;
}

BOOL depth_set_model_file(int i, const wchar_t *path)
{
    wchar_t d[SP_MAX_PATH], p[SP_MAX_PATH];
    char *text = utf8_from_wide(path, NULL);
    depth_model_dir(i, d, SP_COUNTOF(d));
    path_join(p, SP_COUNTOF(p), d, L"path.txt");
    BOOL ok = text && dir_create_recursive(d) && write_file(p, text, strlen(text));
    free(text);
    return ok;
}

#ifdef _WIN32
BOOL depth_choose_model(int i, HWND owner)
{
    IFileOpenDialog *dlg = NULL;
    IShellItem *it = NULL;
    PWSTR path = NULL;
    BOOL ok = FALSE;
    static const COMDLG_FILTERSPEC filter[] = { { L"ONNX model", L"*.onnx" } };
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&dlg))) return FALSE;
    IFileOpenDialog_SetFileTypes(dlg, (UINT)SP_COUNTOF(filter), filter);
    IFileOpenDialog_SetTitle(dlg, L"Choose your SHARP .onnx");
    if (SUCCEEDED(IFileOpenDialog_Show(dlg, owner)) && SUCCEEDED(IFileOpenDialog_GetResult(dlg, &it)) &&
        SUCCEEDED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &path))) {
        if (depth_model_has_weights(path)) ok = depth_set_model_file(i, path);
        else app_notice(NOTICE_ERROR, L"Its weights are missing. Keep the .onnx.data file beside the .onnx.");
        CoTaskMemFree(path);
    }
    SP_RELEASE(it);
    IFileOpenDialog_Release(dlg);
    return ok;
}
#endif

/* Links, else (copy) copies, the files into the model's folder after clearing it. FALSE: the folder has no whole model. */
static BOOL keep_files(int i, const wchar_t *srcDir, const wchar_t *dir, const wchar_t *src, wchar_t (*files)[MAX_PATH], int n, BOOL copy)
{
    wchar_t pat[SP_MAX_PATH], from[SP_MAX_PATH], to[SP_MAX_PATH];
    WIN32_FIND_DATAW fd;
    int done = 0;
    path_join(to, SP_COUNTOF(to), dir, L"link.test");
    DeleteFileW(to);
    BOOL links = CreateHardLinkW(to, src, NULL);
    if (links) DeleteFileW(to);
    if (!links && !copy) return FALSE;             /* off the worker: the old model stays until a job can copy */
    path_join(pat, SP_COUNTOF(pat), dir, L"*");
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || str_ieq(fd.cFileName, L"path.txt") || str_ieq(fd.cFileName, L"backend.json") ||
                str_ieq(fd.cFileName, L"licence.txt")) continue;
            path_join(to, SP_COUNTOF(to), dir, fd.cFileName);
            DeleteFileW(to);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    for (int k = 0; k < n; k++) {
        path_join(from, SP_COUNTOF(from), srcDir, files[k]);
        path_join(to, SP_COUNTOF(to), dir, files[k]);
        if (CreateHardLinkW(to, from, NULL) || (copy && CopyFileW(from, to, FALSE))) done++;
    }
    if (done == n) return TRUE;
    LOGW(L"depth: could not keep %ls in the data folder", depth_model(i)->name);
    for (int k = 0; k < n; k++) {
        path_join(to, SP_COUNTOF(to), dir, files[k]);
        DeleteFileW(to);
    }
    return FALSE;
}

/* The chosen model and the weights its graph names into the model's folder, so it stays when the original goes. On any
 * doubt it stays where it is and path.txt keeps pointing there. Off the worker (copy FALSE) it only links, which is
 * instant; a copy of gigabytes waits for a job. */
static void keep_user_model(int i, BOOL copy)
{
    wchar_t src[SP_MAX_PATH], srcDir[SP_MAX_PATH], dir[SP_MAX_PATH], txt[SP_MAX_PATH], (*files)[MAX_PATH] = NULL;
    if (!depth_model(i)->user || !user_model_path(i, src, SP_COUNTOF(src)) || !file_exists(src) || !depth_model_has_weights(src)) return;
    depth_model_dir(i, dir, SP_COUNTOF(dir));
    path_dirname(srcDir, SP_COUNTOF(srcDir), src);
    path_join(txt, SP_COUNTOF(txt), dir, L"path.txt");
    if (str_ieq(srcDir, dir)) {
        DeleteFileW(txt);
        return;
    }
    int n = weight_files(src, &files);
    if (n < 0) return;
    str_copy(files[n++], MAX_PATH, path_filename(src));
    if (keep_files(i, srcDir, dir, src, files, n, copy)) {
        DeleteFileW(txt);
        LOGI(L"depth: keeping %ls in %ls (%d files)", depth_model(i)->name, dir, n);
    }
    free(files);
}

BOOL depth_runtime_ready(void)
{
    wchar_t ortDir[SP_MAX_PATH], dll[SP_MAX_PATH];
    in_depth(ortDir, SP_COUNTOF(ortDir), L"ort");
    path_join(dll, SP_COUNTOF(dll), ortDir, ORT_FILE);
    return file_is(dll, ORT_DLL_SIZE, ORT_DLL_SHA);
}

static BOOL ensure_runtime(DepthJob *j)
{
    wchar_t ortDir[SP_MAX_PATH], dll[SP_MAX_PATH];
    in_depth(ortDir, SP_COUNTOF(ortDir), L"ort");
    path_join(dll, SP_COUNTOF(dll), ortDir, ORT_FILE);
    if (!depth_runtime_ready()) {                                 /* the DLL is code we load: always verified */
        wchar_t pkg[SP_MAX_PATH], tar[SP_MAX_PATH], cmd[2200];
        DWORD code = 1;
        if (!dir_create_recursive(ortDir)) {
            fail(j, L"Could not create the depth folder in the data folder.");
            return FALSE;
        }
        path_join(pkg, SP_COUNTOF(pkg), ortDir, L"runtime.pkg");
        if (!download(j, L"Downloading ONNX Runtime", ORT_URL, ORT_PKG_SIZE, ORT_PKG_SHA, pkg)) return FALSE;
        set_status(-1, L"Unpacking ONNX Runtime…");
        GetSystemDirectoryW(tar, SP_COUNTOF(tar));
        path_join(tar, SP_COUNTOF(tar), tar, L"tar.exe");
#ifdef _WIN32
        str_printf(cmd, SP_COUNTOF(cmd),
                   L"\"%ls\" -xf \"%ls\" -C \"%ls\" --strip-components 3 runtimes/win-x64/native/onnxruntime.dll "
                   L"runtimes/win-x64/native/onnxruntime_providers_shared.dll", tar, pkg, ortDir);
#elif defined(__APPLE__)
        str_printf(cmd, SP_COUNTOF(cmd), L"/usr/bin/unzip -o -j \"%ls\" runtimes/osx-arm64/native/libonnxruntime.dylib -d \"%ls\"", pkg, ortDir);
        (void)tar;
#else
        /* a zip: unzip, else bsdtar, else Python, whichever the distro has */
        str_printf(cmd, SP_COUNTOF(cmd),
                   L"/bin/sh -c \"cd '%ls' && m=runtimes/linux-x64/native/libonnxruntime.so && "
                   L"{ unzip -o -j -q '%ls' $m || bsdtar -xf '%ls' --strip-components 3 $m || "
                   L"python3 -c 'import sys,zipfile; open(sys.argv[3],sys.argv[4]).write(zipfile.ZipFile(sys.argv[1]).read(sys.argv[2]))' "
                   L"'%ls' $m libonnxruntime.so wb; } && mv -f libonnxruntime.so " ORT_FILE L"\"", ortDir, pkg, pkg, pkg);
        (void)tar;
#endif
        BOOL ok = run_hidden(j, cmd, 120000, &code) && code == 0 && file_is(dll, ORT_DLL_SIZE, ORT_DLL_SHA);
        DeleteFileW(pkg);
        if (!ok) {
            fail(j, L"ONNX Runtime could not be unpacked.");
            return FALSE;
        }
        LOGI(L"depth: installed ONNX Runtime 1.24.4");
    }
    return TRUE;
}

static BOOL ensure_assets(DepthJob *j)
{
    wchar_t dir[SP_MAX_PATH], file[SP_MAX_PATH], what[160];
    const DepthModel *m = depth_model(j->model);
    if (!ensure_runtime(j)) return FALSE;
    if (depth_model_ready(j->model)) {
        if (m->user) {
            set_status(-1, L"Keeping your model…");
            keep_user_model(j->model, TRUE);
        }
        return TRUE;
    }
    if (m->user && !depth_model_accepted(j->model)) {
        fail(j, L"Accept SHARP's licence in the model list first, or choose your own .onnx.");
        return FALSE;
    }
    depth_model_dir(j->model, dir, SP_COUNTOF(dir));
    if (!dir_create_recursive(dir)) {
        fail(j, L"Could not create the depth folder in the data folder.");
        return FALSE;
    }
    /* weights first: a user model counts as there once its .onnx is, so the graph comes last */
    str_printf(what, SP_COUNTOF(what), L"Downloading %ls", m->name);
    model_data_file(j->model, file, SP_COUNTOF(file));                  /* data, hashed when it is downloaded */
    if (m->dataUrl && !file_is(file, m->dataSize, NULL) && !download(j, what, m->dataUrl, m->dataSize, m->dataSha, file)) return FALSE;
    if (m->user) path_join(file, SP_COUNTOF(file), dir, L"model.onnx");
    else depth_model_file(j->model, file, SP_COUNTOF(file));
    if (!file_is(file, m->size, NULL) && !download(j, what, m->url, m->size, m->sha, file)) return FALSE;
    LOGI(L"depth: installed %ls", m->name);
    return TRUE;
}

void depth_motion_model(wchar_t *out, size_t cap) { in_depth(out, cap, L"models\\upernet-convnext-tiny\\model.onnx"); }

BOOL depth_motion_model_ready(void)
{
    wchar_t file[SP_MAX_PATH];
    depth_motion_model(file, SP_COUNTOF(file));
    return file_is(file, SEG_SIZE, NULL);
}

void depth_motion_model_delete(void)
{
    wchar_t file[SP_MAX_PATH], dir[SP_MAX_PATH];
    depth_motion_model(file, SP_COUNTOF(file));
    DeleteFileW(file);
    path_dirname(dir, SP_COUNTOF(dir), file);
    RemoveDirectoryW(dir);
}

BOOL depth_busy_any(void) { return g_job != NULL; }

int adult_model_count(void) { return (int)SP_COUNTOF(k_adultModels); }

const AdultModel *adult_model_at(int i) { return i >= 0 && i < adult_model_count() ? &k_adultModels[i] : NULL; }

int adult_model_find(const wchar_t *key)
{
    for (int i = 0; key && i < adult_model_count(); i++)
        if (str_ieq(key, k_adultModels[i].key)) return i;
    return -1;
}

const AdultModel *adult_model(void) { return &k_adultModels[SP_MAX(0, adult_model_find(g_app.cfg.s.adultModel))]; }

void adult_model_file_for(const AdultModel *m, wchar_t *out, size_t cap)
{
    wchar_t rel[96];
    str_printf(rel, SP_COUNTOF(rel), L"models\\%ls\\model.onnx", m->dir);
    in_depth(out, cap, rel);
}

BOOL adult_model_ready_for(const AdultModel *m)
{
    wchar_t file[SP_MAX_PATH];
    adult_model_file_for(m, file, SP_COUNTOF(file));
    return file_is(file, m->size, NULL) && depth_runtime_ready();
}

BOOL adult_model_ready(void) { return adult_model_ready_for(adult_model()); }

BOOL adult_model_choose(const wchar_t *key)
{
    int i = adult_model_find(key);
    if (i < 0) return FALSE;
    if (!str_ieq(g_app.cfg.s.adultModel, k_adultModels[i].key)) {
        str_copy(g_app.cfg.s.adultModel, SP_COUNTOF(g_app.cfg.s.adultModel), k_adultModels[i].key);
        app_save_config();
        adult_model_changed();
        PostMessageW(g_app.shellWnd, WM_SP_STORE, 4, 0);   /* the Store judges every card again */
    }
    ui_on_config_changed();
    return TRUE;
}

static void adult_model_delete(const AdultModel *m)
{
    wchar_t file[SP_MAX_PATH], dir[SP_MAX_PATH];
    adult_model_file_for(m, file, SP_COUNTOF(file));
    DeleteFileW(file);
    path_dirname(dir, SP_COUNTOF(dir), file);
    RemoveDirectoryW(dir);
}

void depth_upscale_model(wchar_t *out, size_t cap)
{
    in_depth(out, cap, L"models\\upscale\\model.onnx");
}

BOOL upscale_model_ready(void)
{
    wchar_t file[SP_MAX_PATH];
    depth_upscale_model(file, SP_COUNTOF(file));
    return file_is(file, UPS_SIZE, UPS_SHA) && depth_runtime_ready();
}

/* Which wallpapers Real-ESRGAN works on ahead of time: local videos, and on Linux and macOS local pictures too (their
 * plugin and engine show files; Windows' image renderer runs the model itself). A GIF is left out: one frame of it. */
static int upscale_cached(const WallpaperEntry *e)
{
    if (!e || (e->flags & (WPFLAG_YTDLP | WPFLAG_DEPTH)) || !e->id[0]) return 0;
    if (e->type == WP_VIDEO) return 1;
#ifndef _WIN32
    if (e->type == WP_IMAGE && !str_ieq(path_ext(e->path), L".gif")) return 2;
#endif
    return 0;
}

/* The largest display (span: the whole box): an upscaled picture is made to cover it. */
static void upscale_display(int *w, int *h)
{
    *w = 1920;
    *h = 1080;
    for (int i = 0; i < g_app.monCount; i++) {
        int mw = g_app.mons[i].rect.right - g_app.mons[i].rect.left, mh = g_app.mons[i].rect.bottom - g_app.mons[i].rect.top;
        if (i == 0 || mw * mh > *w * *h) { *w = mw; *h = mh; }
    }
}

BOOL depth_upscale_video_path(const WallpaperEntry *e, wchar_t *out, size_t cap)
{
    WIN32_FILE_ATTRIBUTE_DATA fd;
    int kind = upscale_cached(e);
    if (!kind || !file_exists(e->path) || !GetFileAttributesExW(e->path, GetFileExInfoStandard, &fd)) return FALSE;
    uint64_t h = 1469598103934665603ULL;
    const wchar_t *p = e->path;
    for (; *p; p++) { h ^= (uint16_t)*p; h *= 1099511628211ULL; }
    uint64_t size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    uint64_t time = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
    h ^= size; h *= 1099511628211ULL;
    h ^= time; h *= 1099511628211ULL;
    if (kind == 2) {                                   /* a picture is made for the display it covers */
        int dw, dh;
        upscale_display(&dw, &dh);
        h ^= (uint64_t)dw << 16 | (uint64_t)dh; h *= 1099511628211ULL;
    }
    wchar_t dir[SP_MAX_PATH];
    in_depth(dir, SP_COUNTOF(dir), L"upscale-cache");
    wchar_t name[SP_ID_LEN + 32];
    str_printf(name, SP_COUNTOF(name), L"%ls-%016llX.%ls", e->id, (unsigned long long)h, kind == 2 ? L"png" : L"mkv");
    path_join(out, cap, dir, name);
    return TRUE;
}

BOOL depth_upscale_video_ready(const WallpaperEntry *e)
{
    wchar_t path[SP_MAX_PATH];
    return depth_upscale_video_path(e, path, SP_COUNTOF(path)) && file_exists(path);
}

void upscale_model_delete(void)
{
    wchar_t file[SP_MAX_PATH], dir[SP_MAX_PATH];
    depth_upscale_model(file, SP_COUNTOF(file));
    DeleteFileW(file);
    path_dirname(dir, SP_COUNTOF(dir), file);
    RemoveDirectoryW(dir);
}

void depth_model_delete(int i)
{
    if (i < 0 || i >= (int)SP_COUNTOF(k_models)) return;
    wchar_t f[SP_MAX_PATH], dir[SP_MAX_PATH];
    depth_model_file(i, f, SP_COUNTOF(f));
    DeleteFileW(f);
    model_data_file(i, f, SP_COUNTOF(f));
    DeleteFileW(f);
    depth_model_dir(i, dir, SP_COUNTOF(dir));
    wchar_t bj[SP_MAX_PATH];
    path_join(bj, SP_COUNTOF(bj), dir, L"backend.json");
    DeleteFileW(bj);
    wchar_t pt[SP_MAX_PATH];
    path_join(pt, SP_COUNTOF(pt), dir, L"path.txt");
    DeleteFileW(pt);
    licence_file(i, pt, SP_COUNTOF(pt));
    DeleteFileW(pt);
    RemoveDirectoryW(dir);
    g_gen++;
}

static const struct {
    const wchar_t *key;
    const wchar_t *name;
    const wchar_t *desc;
    int            depthIdx;
    int64_t        size;
} k_mgrModels[] = {
    { L"da2-small", L"Depth Anything 2 Small", L"Fast and light depth estimation", 0, 99060839 },
    { L"da2-base",  L"Depth Anything 2 Base",  L"Sharper edges and finer detail", 1, 388917010 },
    { L"da2-large", L"Depth Anything 2 Large", L"Detailed depth, wants strong GPU", 2, 1336922232 },
    { L"da3-small", L"Depth Anything 3 Small", L"Newer and steadier for videos", 3, 640691 + 104702464 },
    { L"da3-base",  L"Depth Anything 3 Base",  L"Solid shapes and accurate depth", 4, 646912 + 412068352 },
    { L"da3-large", L"Depth Anything 3 Large", L"Heavyweight, high-accuracy depth", 5, 1093118 + 1381741568 },
    { L"motion",    L"ADE20K Motion Regions",  L"Segments sky, water, and plants", -1, SEG_SIZE },
    { L"upscale",   L"Real-ESRGAN Upscaling",  L"Deblurs and sharpens videos & images", -2, UPS_SIZE },
};
#define MGR_ADULT ((int)SP_COUNTOF(k_mgrModels))  /* the adult filter's models follow: k_adultModels */

int model_mgr_count(void)
{
    return MGR_ADULT + adult_model_count();
}

int model_mgr_adult(int index)
{
    return index >= MGR_ADULT && index < model_mgr_count() ? index - MGR_ADULT : -1;
}

BOOL model_mgr_ready(int index)
{
    if (model_mgr_adult(index) >= 0) return adult_model_ready_for(adult_model_at(model_mgr_adult(index)));
    if (index < 0 || index >= (int)SP_COUNTOF(k_mgrModels)) return FALSE;
    int di = k_mgrModels[index].depthIdx;
    if (di >= 0) return depth_model_ready(di);
    if (di == -1) return depth_motion_model_ready();
    if (di == -2) return upscale_model_ready();
    return FALSE;
}

BOOL model_mgr_in_use(int index)
{
    if (!g_job || index < 0 || index >= (int)SP_COUNTOF(k_mgrModels)) return FALSE;
    int di = k_mgrModels[index].depthIdx;
    return di >= 0 && g_job->fetchKind == 0 && g_job->model == di;
}

int model_mgr_downloading_index(void)
{
    if (!g_job) return -1;
    if (g_job->fetchKind == 1) return 6;
    if (g_job->fetchKind == 2) return 7;
    if (g_job->fetchKind == 4) return MGR_ADULT + g_job->model;
    if (g_job->fetchKind == 0 && !g_job->id[0] && !g_job->outFile[0]) {
        for (int i = 0; i < 6; i++) {
            if (k_mgrModels[i].depthIdx == g_job->model) return i;
        }
    }
    return -1;
}

BOOL model_mgr_get(int index, AppModelInfo *out)
{
    const AdultModel *am = adult_model_at(model_mgr_adult(index));
    if (out && am) {
        out->index = index;
        out->key = am->key;
        out->name = am->name;
        out->desc = am->desc;
        out->size = am->size;
        out->ready = model_mgr_ready(index);
        out->downloading = (model_mgr_downloading_index() == index);
        return TRUE;
    }
    if (!out || index < 0 || index >= (int)SP_COUNTOF(k_mgrModels)) return FALSE;
    out->index = index;
    out->key = k_mgrModels[index].key;
    out->name = k_mgrModels[index].name;
    out->desc = k_mgrModels[index].desc;
    out->size = k_mgrModels[index].size;
    out->ready = model_mgr_ready(index);
    out->downloading = (model_mgr_downloading_index() == index);
    return TRUE;
}

static DWORD WINAPI worker(LPVOID p);

BOOL model_mgr_download(int index)
{
    if (g_job || index < 0 || index >= model_mgr_count() || model_mgr_ready(index)) return FALSE;
    int ai = model_mgr_adult(index), di = ai >= 0 ? -3 : k_mgrModels[index].depthIdx;
    const wchar_t *name = ai >= 0 ? k_adultModels[ai].name : k_mgrModels[index].name;
    DepthJob *j = (DepthJob *)calloc(1, sizeof *j);
    if (!j) return FALSE;
    j->cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (di >= 0) {
        j->model = di;
        j->fetchKind = 0;
    } else if (di == -1) {
        j->fetchKind = 1;
    } else if (di == -2) {
        j->fetchKind = 2;
    } else if (di == -3) {
        j->fetchKind = 4;
        j->model = ai;
    }
    AcquireSRWLockExclusive(&g_lock);
    g_state.busy = 1;
    g_state.percent = -1;
    g_state.failed = 0;
    str_printf(g_state.text, SP_COUNTOF(g_state.text), L"Downloading %ls…", name);
    g_state.id[0] = 0;
    ReleaseSRWLockExclusive(&g_lock);
    g_job = j;
    g_thread = j->cancel ? CreateThread(NULL, 0, worker, j, 0, NULL) : NULL;
    if (!g_thread) {
        g_job = NULL;
        if (j->cancel) CloseHandle(j->cancel);
        free(j);
        AcquireSRWLockExclusive(&g_lock);
        g_state.busy = 0;
        g_state.percent = -1;
        g_state.failed = 1;
        str_copy(g_state.text, SP_COUNTOF(g_state.text), L"Could not start the download.");
        ReleaseSRWLockExclusive(&g_lock);
        ui_on_status();
        return FALSE;
    }
    ui_on_status();
    return TRUE;
}

BOOL adult_model_fetch(void) { return model_mgr_download(MGR_ADULT + SP_MAX(0, adult_model_find(adult_model()->key))); }

BOOL depth_upscale_video_start(const WallpaperEntry *e)
{
    wchar_t cache[SP_MAX_PATH], dir[SP_MAX_PATH];
    if (!e || !upscale_model_ready() || depth_upscale_video_ready(e) || g_job ||
        !depth_upscale_video_path(e, cache, SP_COUNTOF(cache))) return FALSE;
    path_dirname(dir, SP_COUNTOF(dir), cache);
    if (!dir_create_recursive(dir)) return FALSE;
    DepthJob *j = (DepthJob *)calloc(1, sizeof *j);
    if (!j) return FALSE;
    j->cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!j->cancel) { free(j); return FALSE; }
    j->fetchKind = 3;
    j->video = upscale_cached(e) == 1;
    upscale_display(&j->upW, &j->upH);
    str_copy(j->id, SP_COUNTOF(j->id), e->id);
    str_copy(j->source, SP_COUNTOF(j->source), e->path);
    str_copy(j->outFile, SP_COUNTOF(j->outFile), cache);
    AcquireSRWLockExclusive(&g_lock);
    g_state.busy = 1;
    g_state.failed = 0;
    g_state.percent = 0;
    str_copy(g_state.id, SP_COUNTOF(g_state.id), e->id);
    str_copy(g_state.text, SP_COUNTOF(g_state.text), j->video ? L"Preparing Real-ESRGAN video cache…" : L"Upscaling the picture with Real-ESRGAN…");
    ReleaseSRWLockExclusive(&g_lock);
    g_job = j;
    g_thread = CreateThread(NULL, 0, worker, j, 0, NULL);
    if (!g_thread) {
        g_job = NULL;
        CloseHandle(j->cancel);
        free(j);
        AcquireSRWLockExclusive(&g_lock);
        g_state.busy = 0;
        g_state.percent = -1;
        g_state.failed = 1;
        str_copy(g_state.text, SP_COUNTOF(g_state.text), L"Could not start Real-ESRGAN video processing.");
        ReleaseSRWLockExclusive(&g_lock);
        ui_on_status();
        return FALSE;
    }
    ui_on_status();
    return TRUE;
}

void depth_upscale_video_auto(void)
{
    if (!upscale_model_ready() || g_job) return;
    for (int i = 0; i < g_app.monCount; i++) {
        WallpaperEntry *e = config_find(&g_app.cfg, app_wallpaper_for(g_app.mons[i].id));
        if (upscale_cached(e) && wpapi_load_upscale(e->id) == UPSCALE_REALESRGAN && depth_upscale_video_start(e)) return;
    }
    WallpaperEntry *e = config_find(&g_app.cfg, app_wallpaper_for(NULL));
    if (upscale_cached(e) && wpapi_load_upscale(e->id) == UPSCALE_REALESRGAN) depth_upscale_video_start(e);
}

/* Customise's Upscaling (the window and `screenplus upscale`): Real-ESRGAN without its model downloads it first (the
 * setting is kept and takes effect when it is there); a cached video or picture is made, and shown once it exists.
 * FALSE: the download could not start. */
BOOL upscale_choose(WallpaperEntry *e, int mode)
{
    if (!e) return FALSE;
    int previous = wpapi_load_upscale(e->id);
    if (mode == UPSCALE_REALESRGAN && !upscale_model_ready()) {
        if (model_mgr_downloading_index() != 7 && !model_mgr_download(7)) return FALSE;
        wpapi_save_upscale(e->id, mode);
        return TRUE;
    }
    wpapi_save_upscale(e->id, mode);
    if (upscale_cached(e) && (previous == UPSCALE_REALESRGAN || mode == UPSCALE_REALESRGAN)) {
        if (mode == UPSCALE_REALESRGAN && !depth_upscale_video_ready(e)) depth_upscale_video_start(e);
        if (depth_upscale_video_ready(e) || previous == UPSCALE_REALESRGAN) app_restart_renderer();
        else app_apply_customise();
    } else app_apply_customise();
    return TRUE;
}

BOOL model_mgr_delete(int index)
{
    if (index < 0 || index >= model_mgr_count() || !model_mgr_ready(index) || model_mgr_in_use(index)) return FALSE;
    const AdultModel *am = adult_model_at(model_mgr_adult(index));
    if (am) {
        int chosen = am == adult_model();
        if (chosen) adult_model_changed();         /* its child lets the file go */
        adult_model_delete(am);
        if (model_mgr_ready(index)) return FALSE;
        if (chosen) {                              /* the filter moves to a model that is here, else the default */
            int to = 0;
            for (int i = 0; i < adult_model_count(); i++)
                if (adult_model_ready_for(&k_adultModels[i])) { to = i; break; }
            adult_model_choose(k_adultModels[to].key);
        }
        ui_on_config_changed();
        return TRUE;
    }
    int di = k_mgrModels[index].depthIdx;
    if (di >= 0) depth_model_delete(di);
    else if (di == -1) depth_motion_model_delete();
    else if (di == -2) upscale_model_delete();
    if (model_mgr_ready(index)) return FALSE;      /* a failed filesystem delete must not be reported as success */

    if (di >= 0 && str_ieq(g_app.cfg.s.depthModel, k_mgrModels[index].key)) {
        int fallback = -1;
        for (int i = 0; i < (int)SP_COUNTOF(k_mgrModels); i++) {
            if (i != index && k_mgrModels[i].depthIdx >= 0 && model_mgr_ready(i)) { fallback = i; break; }
        }
        if (fallback < 0) {
            for (int i = 0; i < (int)SP_COUNTOF(k_mgrModels); i++) {
                if (i != index && k_mgrModels[i].depthIdx >= 0) { fallback = i; break; }
            }
        }
        if (fallback >= 0) {
            str_copy(g_app.cfg.s.depthModel, SP_COUNTOF(g_app.cfg.s.depthModel), k_mgrModels[fallback].key);
            app_save_config();
        }
    }
    if (di == -2) app_apply_customise();       /* loaded renderers must stop using Sharp immediately */
    ui_on_config_changed();
    ui_on_customise_changed();
    return TRUE;
}

/* The motion model is a bonus: if it can't be fetched the picture still gets its depth, just no motion. */
static BOOL ensure_motion(DepthJob *j)
{
    wchar_t file[SP_MAX_PATH], dir[SP_MAX_PATH];
    depth_motion_model(file, SP_COUNTOF(file));
    if (file_is(file, SEG_SIZE, NULL)) return TRUE;
    path_dirname(dir, SP_COUNTOF(dir), file);
    if (dir_create_recursive(dir) && download(j, L"Downloading the motion model", SEG_URL, SEG_SIZE, SEG_SHA, file)) {
        LOGI(L"depth: installed the motion model (UperNet ConvNeXt-Tiny)");
        return TRUE;
    }
    if (cancelled(j)) return FALSE;
    LOGW(L"depth: no motion model (%ls); the picture gets depth only", j->error);
    j->error[0] = 0;
    return TRUE;
}

/* A picture made before motion existed, or before its model was there, is looked at once more. */
static BOOL motion_missing(const wchar_t *dir)
{
    wchar_t a[SP_MAX_PATH], b[SP_MAX_PATH], m[SP_MAX_PATH];
    depth_motion_model(m, SP_COUNTOF(m));
    path_join(a, SP_COUNTOF(a), dir, L"motion.png");
    path_join(b, SP_COUNTOF(b), dir, L"motion.none");
    return file_exists(m) && !file_exists(a) && !file_exists(b);
}

static BOOL is_local_video(const WallpaperEntry *e)
{
    return e->type == WP_VIDEO && !(e->flags & (WPFLAG_URL | WPFLAG_YTDLP)) && !wallpaper_is_url(e->path);
}

BOOL depth_can_cool(const WallpaperEntry *e)
{
    return (e->type == WP_IMAGE || is_local_video(e)) && !e->missing && !(e->flags & WPFLAG_PPTX) && !str_ieq(path_ext(e->path), L".gif");
}

BOOL depth_ready(void)
{
    wchar_t dll[SP_MAX_PATH];
    in_depth(dll, SP_COUNTOF(dll), L"ort\\" ORT_FILE);
    return file_exists(dll) && depth_model_ready(chosen_model());
}

/* ---------------------------------------------------------------- how well this PC runs a model */

typedef struct Measured { double gpuMs, cpuMs, gpuRun, cpuRun; } Measured;   /* the child's backend.json */

static void measured(int i, Measured *out)
{
    static Measured cache[SP_COUNTOF(k_models)];
    static int gen[SP_COUNTOF(k_models)];
    i = SP_CLAMP(i, 0, (int)SP_COUNTOF(k_models) - 1);
    if (gen[i] != g_gen) {
        wchar_t p[SP_MAX_PATH];
        Measured m = { 0 };
        depth_model_dir(i, p, SP_COUNTOF(p));
        path_join(p, SP_COUNTOF(p), p, L"backend.json");
        JVal *j = file_exists(p) ? json_parse_file(p) : NULL;
        if (j) {
            m.gpuMs = json_num(json_get(j, "gpu_ms"), 0.0);
            m.cpuMs = json_num(json_get(j, "cpu_ms"), 0.0);
            m.gpuRun = json_num(json_get(j, "gpu_run_ms"), 0.0);
            m.cpuRun = json_num(json_get(j, "cpu_run_ms"), 0.0);
            json_free(j);
        }
        cache[i] = m;
        gen[i] = g_gen;
    }
    *out = cache[i];
}

typedef struct Pc { double vramGb, ramGb; int threads, discrete; } Pc;

static const Pc *pc(void)
{
    static Pc p;
    static int done;
    if (done) return &p;
    done = 1;
#ifndef _WIN32
    p.threads = SP_MAX(1, (int)sysconf(_SC_NPROCESSORS_ONLN));
    p.ramGb = (double)sysconf(_SC_PHYS_PAGES) * (double)sysconf(_SC_PAGE_SIZE) / 1073741824.0;
    p.vramGb = p.ramGb * 0.5;           /* no GPU path here: models run on the CPU, from the RAM */
    p.discrete = 0;
#else
    MEMORYSTATUSEX ms = { sizeof ms };
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    p.threads = SP_MAX(1, (int)si.dwNumberOfProcessors);
    if (GlobalMemoryStatusEx(&ms)) p.ramGb = ms.ullTotalPhys / 1073741824.0;
    IDXGIFactory1 *fac = NULL;
    if (SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&fac))) {    /* the GPU with the most memory of its own */
        IDXGIAdapter1 *ad = NULL;
        for (UINT i = 0; SUCCEEDED(IDXGIFactory1_EnumAdapters1(fac, i, &ad)); i++) {
            DXGI_ADAPTER_DESC1 d;
            if (SUCCEEDED(IDXGIAdapter1_GetDesc1(ad, &d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                double own = d.DedicatedVideoMemory / 1073741824.0;
                int discrete = own >= 1.5;          /* integrated GPUs report a small carve-out and share the RAM */
                double usable = discrete ? own : d.SharedSystemMemory / 1073741824.0 * 0.5;
                if (discrete > p.discrete || (discrete == p.discrete && usable > p.vramGb)) {
                    p.discrete = discrete;
                    p.vramGb = usable;
                }
            }
            SP_RELEASE(ad);
        }
        SP_RELEASE(fac);
    }
#endif
    LOGI(L"depth: this PC: %.1f GB %ls GPU memory, %.1f GB RAM, %d threads", p.vramGb, p.discrete ? L"dedicated" : L"shared",
         p.ramGb, p.threads);
    return &p;
}

/* Rough figures for Depth Anything 2 Small (one 924x518 frame) where nothing was measured yet. */
static double guess_gpu_run(const Pc *p)
{
    return !p->discrete ? 300.0 : p->vramGb >= 11.0 ? 25.0 : p->vramGb >= 7.0 ? 40.0 : p->vramGb >= 3.5 ? 70.0 : 130.0;
}

void depth_estimate(int model, double videoSeconds, DepthEstimate *out)
{
    const DepthModel *m = depth_model(model);
    const Pc *p = pc();
    Measured me, ref;
    measured(model, &me);
    measured(0, &ref);
    int canGpu = p->vramGb >= m->gb, canCpu = p->ramGb >= m->gb * 1.5 + 2.0;
    double scale = m->cost / k_models[0].cost, frames = 1.0, extra = videoSeconds > 0 ? 15.0 : 0.0;   /* video: decode + encode */
    /* per frame: what was measured with this model, else Depth Anything 2 Small's measurement scaled, else a guess */
    double gpuRun = me.gpuRun > 0 ? me.gpuRun : ref.gpuRun > 0 ? ref.gpuRun * scale : guess_gpu_run(p) * scale;
    double cpuRun = me.cpuRun > 0 ? me.cpuRun : ref.cpuRun > 0 ? ref.cpuRun * scale : 9000.0 / p->threads * scale;
    double gpuStart = me.gpuMs > me.gpuRun && me.gpuRun > 0 ? me.gpuMs - me.gpuRun : 1500.0 + 400.0 * m->cost;   /* DirectML compiles the graph */
    double cpuStart = me.cpuMs > me.cpuRun && me.cpuRun > 0 ? me.cpuMs - me.cpuRun : 300.0 + 100.0 * m->cost;
    memset(out, 0, sizeof *out);
    if (!canGpu && !canCpu) return;
    if (videoSeconds > 0) frames = SP_MIN(ceil(videoSeconds * DEPTH_VIDEO_FPS), (double)DEPTH_VIDEO_FRAMES);
    double gpu = canGpu ? gpuStart + frames * (gpuRun + extra) : 1e18;
    double cpu = canCpu ? cpuStart + frames * (cpuRun + extra) : 1e18;
    out->gpu = gpu <= cpu;
    out->seconds = SP_MIN(gpu, cpu) / 1000.0;
    /* pictures by their own time; videos by the time per second of video */
    double r = videoSeconds > 0 ? out->seconds / videoSeconds : out->seconds;
    out->level = videoSeconds > 0 ? (r <= 1.0 ? 5 : r <= 3.0 ? 4 : r <= 8.0 ? 3 : r <= 25.0 ? 2 : 1)
                                  : (r <= 3.0 ? 5 : r <= 8.0 ? 4 : r <= 20.0 ? 3 : r <= 60.0 ? 2 : 1);
}

double depth_video_seconds(const wchar_t *path)
{
    static wchar_t last[SP_MAX_PATH];
    static double secs;
    if (!str_ieq(last, path)) {
        str_copy(last, SP_COUNTOF(last), path);
        secs = ffmpeg_duration(path);
    }
    return secs;
}

int depth_entry_model(const WallpaperEntry *e)
{
    const wchar_t *f = path_filename(e->path);
    wchar_t key[40];
    if (!(e->flags & WPFLAG_DEPTH)) return -1;
    if (str_ieq(f, L"index.html")) return 0;
    if (!str_istarts(f, L"index-")) return -1;
    str_copy(key, SP_COUNTOF(key), f + 6);
    wchar_t *dot = wcsrchr(key, L'.');
    if (dot) *dot = 0;
    return depth_model_find(key);
}

/* ---------------------------------------------------------------- the page */

/* The extension a browser can show for a picture of this kind; NULL for HEIC, TIFF and the like (the child
 * process writes a PNG of those). */
static const wchar_t *web_ext(const wchar_t *ext)
{
    static const wchar_t *k[][2] = { { L".jpg", L".jpg" }, { L".jpeg", L".jpg" }, { L".jpe", L".jpg" }, { L".jfif", L".jpg" },
                                     { L".png", L".png" }, { L".bmp", L".bmp" }, { L".webp", L".webp" }, { L".avif", L".avif" } };
    for (size_t i = 0; i < SP_COUNTOF(k); i++) if (str_ieq(ext, k[i][0])) return k[i][1];
    return NULL;
}

/* Each model's depth and page have their own names (the default keeps 1.6's index.html and depth.png), so a
 * switch of model changes the entry's path, which makes the engine load the page again, and switching back to
 * a model used before is instant. */
static void model_name(int model, const wchar_t *base, const wchar_t *ext, wchar_t *out, size_t cap)
{
    if (model <= 0) str_printf(out, cap, L"%ls%ls", base, ext);
    else str_printf(out, cap, L"%ls-%ls%ls", base, depth_model(model)->key, ext);
}

/* The depth is current when it is newer than the picture (switching back to cool is then instant). */
static BOOL depth_current(const wchar_t *source, const wchar_t *depthFile)
{
    WIN32_FILE_ATTRIBUTE_DATA s, d;
    return GetFileAttributesExW(source, GetFileExInfoStandard, &s) && GetFileAttributesExW(depthFile, GetFileExInfoStandard, &d) &&
           CompareFileTime(&d.ftLastWriteTime, &s.ftLastWriteTime) >= 0;
}

/* A SHARP file written before it had detail or colour weights: made again the next time it is asked for. */
static BOOL splat_old(const wchar_t *path)
{
    uint32_t head[8] = { 0 };
    DWORD n = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    BOOL ok = ReadFile(f, head, sizeof head, &n, NULL) && n == sizeof head;
    CloseHandle(f);
    return ok && (head[7] == 0 || memcmp(head, "SPG2", 4) != 0);
}

/* The page from the template (RCDATA): 1 written, 0 already the same (onlyIfChanged), -1 not written, -2 no template. */
static int render_page(const wchar_t *dir, const wchar_t *media, int model, int video, BOOL onlyIfChanged)
{
    int splat = depth_model(model)->splat;
#ifdef _WIN32
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(splat ? IDR_SPLAT_HTML : IDR_DEPTH_HTML), RT_RCDATA);
    HGLOBAL g = r ? LoadResource(NULL, r) : NULL;
    const char *tpl = g ? (const char *)LockResource(g) : NULL;
    if (!tpl) return -2;
    size_t tplSize = SizeofResource(NULL, r);
#else
    wchar_t tplPath[SP_MAX_PATH];                   /* beside the program (macOS: Contents/Resources) */
    path_join(tplPath, SP_COUNTOF(tplPath), paths_resource_dir(), splat ? L"splat.html" : L"depth.html");
    char *tplFile = sp_path_utf8(tplPath);
    FILE *tf = tplFile ? fopen(tplFile, "rb") : NULL;
    free(tplFile);
    if (!tf) return -2;
    static char tplMem[1 << 20];
    size_t tplSize = fread(tplMem, 1, sizeof tplMem, tf);
    fclose(tf);
    const char *tpl = tplMem;
#endif
    wchar_t depthName[64], pageName[64];
    model_name(model, L"depth", video || splat ? L".bin" : L".png", depthName, SP_COUNTOF(depthName));
    model_name(model, L"index", L".html", pageName, SP_COUNTOF(pageName));
    char *img = utf8_from_wide(media, NULL), *dep = utf8_from_wide(depthName, NULL);
    const char *vars[][2] = { { "__IMG__", img }, { "__DEPTH__", dep }, { "__VIDEO__", video ? "1" : "0" } };
    StrBuf b = { 0 };
    const char *p = tpl, *end = tpl + tplSize, *hit;
    while (img && dep && p < end && (hit = (const char *)memchr(p, '_', (size_t)(end - p))) != NULL) {   /* every __NAME__ */
        size_t v = 0;
        while (v < SP_COUNTOF(vars) && !((size_t)(end - hit) >= strlen(vars[v][0]) && memcmp(hit, vars[v][0], strlen(vars[v][0])) == 0)) v++;
        if (v < SP_COUNTOF(vars)) {
            sb_append(&b, p, (size_t)(hit - p));
            sb_puts(&b, vars[v][1]);
            p = hit + strlen(vars[v][0]);
        } else {
            sb_append(&b, p, (size_t)(hit - p) + 1);
            p = hit + 1;
        }
    }
    if (img && dep && p < end) sb_append(&b, p, (size_t)(end - p));
    BOOL built = img && dep && !b.failed;
    free(img);
    free(dep);
    wchar_t page[SP_MAX_PATH], props[SP_MAX_PATH];
    path_join(page, SP_COUNTOF(page), dir, pageName);
    path_join(props, SP_COUNTOF(props), dir, L"LivelyProperties.json");
    int rc = -1;
    if (built && onlyIfChanged) {                  /* the same bytes already there: leave the file (and its time) alone */
        HANDLE f = CreateFileW(page, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER sz;
            char *old = GetFileSizeEx(f, &sz) && (size_t)sz.QuadPart == b.len ? (char *)malloc(b.len + 1) : NULL;
            DWORD n = 0;
            if (old && ReadFile(f, old, (DWORD)b.len, &n, NULL) && n == b.len && memcmp(old, b.p, b.len) == 0) rc = 0;
            free(old);
            CloseHandle(f);
        }
    }
    if (built && rc != 0) rc = write_file(page, b.p, b.len) &&
                               write_file(props, splat ? k_splatProps : k_props, (splat ? sizeof k_splatProps : sizeof k_props) - 1) ? 1 : -1;
    sb_free(&b);
    return rc;
}

static void reencode_progress(int percent) { set_status(percent, L"Making the video playable on this PC…"); }

/* A video WebView2 can't play here (webvideo.c) becomes video.mp4 (H.264), made once: kept while it is newer
 * than the source and isn't the source itself (the hard link has the same size). */
static int page_video(DepthJob *j, wchar_t *name, size_t cap, wchar_t *dst, size_t dcap)
{
    WIN32_FILE_ATTRIBUTE_DATA s, d;
    if (!webvideo_needed(j->source)) return 0;
    str_copy(name, cap, L"video.mp4");
    path_join(dst, dcap, j->dir, name);
    if (GetFileAttributesExW(j->source, GetFileExInfoStandard, &s) && GetFileAttributesExW(dst, GetFileExInfoStandard, &d) &&
        CompareFileTime(&d.ftLastWriteTime, &s.ftLastWriteTime) > 0 &&
        (d.nFileSizeLow != s.nFileSizeLow || d.nFileSizeHigh != s.nFileSizeHigh))
        return 1;
    wchar_t old[SP_MAX_PATH], part[SP_MAX_PATH], other[24];
    str_printf(other, SP_COUNTOF(other), L"video%.8ls", path_ext(j->source));
    path_join(old, SP_COUNTOF(old), j->dir, other);
    DeleteFileW(old);                              /* an earlier link to the source, whatever its extension */
    path_join(part, SP_COUNTOF(part), j->dir, L"reencode.part.mp4");
    reencode_progress(0);
    if (!webvideo_make(j->source, part, j->cancel, reencode_progress) || !MoveFileExW(part, dst, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(part);
        return -1;
    }
    return 1;
}

static BOOL write_page(DepthJob *j)
{
    wchar_t dst[SP_MAX_PATH], name[24];
    const wchar_t *ext = j->video ? path_ext(j->source) : web_ext(path_ext(j->source));
    int re = j->video ? page_video(j, name, SP_COUNTOF(name), dst, SP_COUNTOF(dst)) : 0;
    if (re < 0) {
        fail(j, L"This PC's graphics can't play this HEVC video in the interactive page, and it could not be re-encoded. See screenplus.log.");
        return FALSE;
    }
    if (!re) {
        str_printf(name, SP_COUNTOF(name), L"%ls%.8ls", j->video ? L"video" : L"image", ext ? ext : L".png");
        path_join(dst, SP_COUNTOF(dst), j->dir, name);
    }
    if (re) {
        /* video.mp4 is ready */
    } else if (ext) {
        DeleteFileW(dst);
        if (!CreateHardLinkW(dst, j->source, NULL) && !CopyFileW(j->source, dst, FALSE)) {
            fail(j, j->video ? L"The video could not be copied next to its depth." : L"The picture could not be copied next to its depth map.");
            return FALSE;
        }
    } else if (!file_exists(dst)) {
        fail(j, L"The picture could not be converted for the web page.");
        return FALSE;
    }
    int r = render_page(j->dir, name, j->model, j->video, FALSE);
    if (r < 0) fail(j, r == -2 ? L"The page template is missing from this build." : L"The wallpaper page could not be written to the data folder.");
    return r >= 0;
}

/* Pages made by an older build get this build's page (its fixes) at the next start; nothing is touched when
 * they already match. */
void depth_refresh_pages(void)
{
    keep_user_model(depth_model_find(L"sharp"), FALSE);
    for (int i = 0; i < g_app.cfg.count; i++) {
        const WallpaperEntry *e = &g_app.cfg.items[i];
        wchar_t dir[SP_MAX_PATH], pat[SP_MAX_PATH];
        WIN32_FIND_DATAW fd;
        int video = (e->flags & WPFLAG_DEPTHVIDEO) != 0, model = depth_entry_model(e);
        if (!(e->flags & WPFLAG_DEPTH) || e->type != WP_HTML || model < 0) continue;
        path_dirname(dir, SP_COUNTOF(dir), e->path);
        path_join(pat, SP_COUNTOF(pat), dir, video ? L"video.*" : L"image.*");
        HANDLE h = FindFirstFileW(pat, &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        FindClose(h);
        if (render_page(dir, fd.cFileName, model, video, TRUE) == 1) LOGI(L"depth: updated the page of '%ls'", e->name);
    }
}

/* ---------------------------------------------------------------- the job */

/* mode: DEPTH_AUTO (the child picks the faster of GPU and CPU, testing both the first time) or DEPTH_CRASHED. */
static BOOL infer(DepthJob *j, int mode, int png, DWORD *code)
{
    wchar_t cmd[2400];
    str_printf(cmd, SP_COUNTOF(cmd), L"\"%ls\" --depth \"%ls\" \"%ls\" --model %ls --notify %llx%ls%ls%ls"
#ifndef _WIN32
                                  L" --cpu"
#endif
                                  , paths_exe(), j->source, j->dir,
               depth_model(j->model)->key, (unsigned long long)(uintptr_t)g_app.shellWnd, j->video ? L" --video" : L"",
               mode == DEPTH_CRASHED ? L" --crashed" : L"", png ? L" --png" : L"");
    BOOL ok = run_hidden(j, cmd, j->video ? VIDEO_MS : INFER_MS, code) && *code == 0;
    if (!ok && !cancelled(j)) LOGW(L"depth: the depth process ended with code 0x%lx", *code);
    return ok;
}

/* Why it failed, in words: a Visual C++ runtime that is missing or too old is the usual reason ONNX Runtime
 * can't start or dies. */
static const wchar_t *failure_text(DepthJob *j, DWORD code)
{
    if (code == 2) return j->video ? L"This video could not be read." : L"This picture could not be read.";
    if (code == 5) return L"This video's format can't play in the interactive page (H.264, HEVC, VP9 or AV1 can).";
    if (code == 4 && depth_model(j->model)->user)
        return L"The model could not run. It must be a SHARP export, with its .onnx.data file beside it. See depth.log.";
    if (!vcruntime_ok(NULL, 0))
        return L"This needs the Microsoft Visual C++ Redistributable 14.44 or newer. Run screenplus vcredist install, then try again.";
    return code == 3 ? L"ONNX Runtime could not start. See depth.log."
                     : L"The depth could not be calculated. See depth.log.";
}

static void run(DepthJob *j)
{
    if (j->fetchKind == 1) {
        wchar_t file[SP_MAX_PATH], dir[SP_MAX_PATH];
        depth_motion_model(file, SP_COUNTOF(file));
        path_dirname(dir, SP_COUNTOF(dir), file);
        dir_create_recursive(dir);
        j->ok = download(j, L"Downloading the motion model", SEG_URL, SEG_SIZE, SEG_SHA, file);
        if (!j->ok && !cancelled(j)) fail(j, j->error[0] ? j->error : L"Downloading motion model failed.");
        return;
    }
    if (j->fetchKind == 2) {
        wchar_t file[SP_MAX_PATH], dir[SP_MAX_PATH];
        depth_upscale_model(file, SP_COUNTOF(file));
        path_dirname(dir, SP_COUNTOF(dir), file);
        dir_create_recursive(dir);
        j->ok = ensure_runtime(j) &&
                (file_is(file, UPS_SIZE, UPS_SHA) || download(j, L"Downloading upscaling model", UPS_URL, UPS_SIZE, UPS_SHA, file));
        if (!j->ok && !cancelled(j)) fail(j, j->error[0] ? j->error : L"Downloading upscaling model failed.");
        return;
    }
    if (j->fetchKind == 4) {
        wchar_t file[SP_MAX_PATH], dir[SP_MAX_PATH];
        const AdultModel *m = &k_adultModels[j->model];
        adult_model_file_for(m, file, SP_COUNTOF(file));
        path_dirname(dir, SP_COUNTOF(dir), file);
        dir_create_recursive(dir);
        j->ok = ensure_runtime(j) &&
                (file_is(file, m->size, m->sha) || download(j, L"Downloading the adult filter", m->url, m->size, m->sha, file));
        if (!j->ok && !cancelled(j)) fail(j, j->error[0] ? j->error : L"Downloading the adult filter failed.");
        return;
    }
    if (j->fetchKind == 3) {
        wchar_t tmp[SP_MAX_PATH], cmd[2400];
        DWORD code = 1;
        str_printf(tmp, SP_COUNTOF(tmp), L"%ls.tmp.%ls", j->outFile, j->video ? L"mkv" : L"png");
        DeleteFileW(tmp);
        set_status(j->video ? 0 : -1, j->video ? L"Starting Real-ESRGAN video preprocessing…" : L"Upscaling the picture with Real-ESRGAN…");
        if (j->video)
            str_printf(cmd, SP_COUNTOF(cmd), L"\"%ls\" --upscale-video \"%ls\" \"%ls\" --notify %llx",
                       paths_exe(), j->source, tmp, (unsigned long long)(uintptr_t)g_app.shellWnd);
        else
            str_printf(cmd, SP_COUNTOF(cmd), L"\"%ls\" --upscale-image \"%ls\" \"%ls\" %d %d", paths_exe(), j->source, tmp, j->upW, j->upH);
        j->ok = run_hidden(j, cmd, VIDEO_MS, &code) && code == 0 &&
                MoveFileExW(tmp, j->outFile, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!j->ok) {
            DeleteFileW(tmp);
            if (!cancelled(j)) fail(j, code == 3 ? L"Real-ESRGAN could not start. Check the model and ONNX Runtime." :
                                     j->video ? L"Real-ESRGAN could not finish preprocessing this video." :
                                     L"Real-ESRGAN could not upscale this picture.");
        }
        return;
    }
    wchar_t depthFile[SP_MAX_PATH], name[64];
    if (!ensure_assets(j)) return;
    if (j->outFile[0]) {                           /* one picture's depth map for a wallpaper that reads it */
        DWORD code = 0;
        set_status(-1, L"Finding the depth of the background…");
        model_name(j->model, L"depth", L".png", name, SP_COUNTOF(name));
        path_join(depthFile, SP_COUNTOF(depthFile), j->dir, name);
        if (!dir_create_recursive(j->dir)) {
            fail(j, L"Could not create the depth folder in the data folder.");
            return;
        }
        BOOL ok = infer(j, DEPTH_AUTO, 0, &code);
        if (!ok && !cancelled(j) && code != 2 && code != 3 && code != 4) ok = infer(j, DEPTH_CRASHED, 0, &code);
        if (!ok) {
            fail(j, failure_text(j, code));
            return;
        }
        if (!CopyFileW(depthFile, j->outFile, FALSE)) {
            fail(j, L"The depth map could not be saved next to the wallpaper.");
            return;
        }
        DeleteFileW(depthFile);
        LOGI(L"depth: depth map of '%ls' with %ls -> %ls", path_filename(j->source), depth_model(j->model)->name, j->outFile);
        j->ok = 1;
        return;
    }
    if (!j->id[0]) {
        j->ok = 1;
        return;
    }
    if (!dir_create_recursive(j->dir)) {
        fail(j, L"Could not create the wallpaper's folder in the data folder.");
        return;
    }
    int still = !j->video && !depth_model(j->model)->splat;      /* only still pictures move */
    if (still && !ensure_motion(j)) {
        fail(j, L"Cancelled.");
        return;
    }
    model_name(j->model, L"depth", j->video || depth_model(j->model)->splat ? L".bin" : L".png", name, SP_COUNTOF(name));
    path_join(depthFile, SP_COUNTOF(depthFile), j->dir, name);
    if (!depth_current(j->source, depthFile) || (depth_model(j->model)->splat && splat_old(depthFile)) ||
        (still && motion_missing(j->dir))) {
        set_status(-1, j->video ? L"Finding the depth of every frame…" : L"Finding the depth of the picture…");
        double t0 = time_ms();
        int png = !j->video && web_ext(path_ext(j->source)) == NULL;
        DWORD code = 0;
        BOOL ok = infer(j, DEPTH_AUTO, png, &code);
        if (!ok && !cancelled(j) && code != 2 && code != 3 && code != 4 && code != 5)  /* the process died, the GPU path most likely: */
            ok = infer(j, DEPTH_CRASHED, png, &code);                                   /* once more on the CPU, which then stays the choice */
        if (!ok) {
            fail(j, failure_text(j, code));
            return;
        }
        LOGI(L"depth: analysed '%ls' with %ls in %.1f s", path_filename(j->source), depth_model(j->model)->name, (time_ms() - t0) / 1000.0);
    }
    set_status(-1, L"Building the interactive wallpaper…");
    j->ok = write_page(j);
}

static DWORD WINAPI worker(LPVOID p)
{
    DepthJob *j = (DepthJob *)p;
    run(j);
    PostMessageW(g_app.shellWnd, WM_SP_DEPTH, 1, (LPARAM)j);
    return 0;
}

/* ---------------------------------------------------------------- shell thread */

static BOOL start(const wchar_t *id, int autoStart)
{
    WallpaperEntry *e = NULL;
    if (g_job) return FALSE;
    if (id && id[0] && (!(e = config_find(&g_app.cfg, id)) || !(depth_can_cool(e) || (e->flags & WPFLAG_DEPTH)))) return FALSE;
    /* A shared SPF may contain several already rendered model variants. Selecting one needs only its page and
     * depth map; ONNX Runtime and model weights are unnecessary on the receiving PC. */
    if (e && (e->flags & WPFLAG_DEPTH)) {
        int model = chosen_model(), video = (e->flags & WPFLAG_DEPTHVIDEO) != 0;
        if (!(video && depth_model(model)->splat)) {
            wchar_t dir[SP_MAX_PATH], page[64], depthName[64], pagePath[SP_MAX_PATH], depthPath[SP_MAX_PATH];
            in_depth(dir, SP_COUNTOF(dir), e->id);
            model_name(model, L"index", L".html", page, SP_COUNTOF(page));
            model_name(model, L"depth", video || depth_model(model)->splat ? L".bin" : L".png",
                       depthName, SP_COUNTOF(depthName));
            path_join(pagePath, SP_COUNTOF(pagePath), dir, page);
            path_join(depthPath, SP_COUNTOF(depthPath), dir, depthName);
            if (file_exists(pagePath) && file_exists(depthPath)) {
                str_copy(e->path, SP_COUNTOF(e->path), pagePath);
                app_save_config();
                ui_on_config_changed();
                ui_on_customise_changed();
                app_notice(NOTICE_INFO, L"'%ls' now uses %ls.", e->name, depth_model(model)->name);
                return TRUE;
            }
        }
    }
    DepthJob *j = (DepthJob *)calloc(1, sizeof *j);
    if (!j) return FALSE;
    j->model = chosen_model();
    if (e) {
        str_copy(j->id, SP_COUNTOF(j->id), e->id);
        /* an interactive wallpaper redone with another model: from its original file */
        str_copy(j->source, SP_COUNTOF(j->source), (e->flags & WPFLAG_DEPTH) ? e->thumb : e->path);
        j->video = (e->flags & WPFLAG_DEPTH) ? (e->flags & WPFLAG_DEPTHVIDEO) != 0 : e->type == WP_VIDEO;
        in_depth(j->dir, SP_COUNTOF(j->dir), e->id);
        if (j->video && depth_model(j->model)->splat) j->model = 0;   /* SHARP is pictures only */
        if (!file_exists(j->source)) {
            free(j);
            app_notice(NOTICE_ERROR, L"The original file of '%ls' is gone.", e->name);
            return FALSE;
        }
    }
    j->autoStart = autoStart;
    j->cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    AcquireSRWLockExclusive(&g_lock);
    g_state.busy = 1;
    g_state.failed = 0;
    g_state.percent = -1;
    str_copy(g_state.id, SP_COUNTOF(g_state.id), j->id);
    str_copy(g_state.text, SP_COUNTOF(g_state.text), L"Starting…");
    ReleaseSRWLockExclusive(&g_lock);
    g_job = j;
    g_thread = j->cancel ? CreateThread(NULL, 0, worker, j, 0, NULL) : NULL;
    if (!g_thread) {
        g_job = NULL;
        if (j->cancel) CloseHandle(j->cancel);
        free(j);
        AcquireSRWLockExclusive(&g_lock);
        g_state.busy = 0;
        g_state.failed = 1;
        str_copy(g_state.text, SP_COUNTOF(g_state.text), L"Could not start.");
        ReleaseSRWLockExclusive(&g_lock);
        ui_on_status();
        return FALSE;
    }
    LOGI(L"depth: %ls with %ls%ls", e ? e->name : L"fetching the depth files", depth_model(j->model)->name,
         autoStart ? L" (interactive images setting)" : L"");
    ui_on_status();
    return TRUE;
}

BOOL depth_start(const wchar_t *wallpaperId) { return start(wallpaperId, 0); }

/* The model for a background's depth map: Depth Anything 3 Small when it is there, else the smallest model
 * already downloaded, else the smallest model of all (downloaded now). */
static int file_model(void)
{
    int best = -1, da3 = depth_model_find(L"da3-small");
    if (da3 >= 0 && depth_model_ready(da3)) return da3;
    for (int pass = 0; pass < 2 && best < 0; pass++)
        for (int i = 0; i < (int)SP_COUNTOF(k_models); i++)
            if (!k_models[i].splat && (pass || depth_model_ready(i)) &&
                (best < 0 || k_models[i].size + k_models[i].dataSize < k_models[best].size + k_models[best].dataSize))
                best = i;
    return best;
}

BOOL depth_make_file(const wchar_t *image, const wchar_t *outPng)
{
    if (g_job) return FALSE;
    DepthJob *j = (DepthJob *)calloc(1, sizeof *j);
    if (!j) return FALSE;
    j->model = file_model();
    str_copy(j->source, SP_COUNTOF(j->source), image);
    str_copy(j->outFile, SP_COUNTOF(j->outFile), outPng);
    in_depth(j->dir, SP_COUNTOF(j->dir), L"file-job");
    j->cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    AcquireSRWLockExclusive(&g_lock);
    g_state.busy = 1;
    g_state.failed = 0;
    g_state.percent = -1;
    g_state.id[0] = 0;
    str_copy(g_state.text, SP_COUNTOF(g_state.text), L"Starting…");
    ReleaseSRWLockExclusive(&g_lock);
    g_job = j;
    g_thread = j->cancel ? CreateThread(NULL, 0, worker, j, 0, NULL) : NULL;
    if (!g_thread) {
        g_job = NULL;
        if (j->cancel) CloseHandle(j->cancel);
        free(j);
        AcquireSRWLockExclusive(&g_lock);
        g_state.busy = 0;
        ReleaseSRWLockExclusive(&g_lock);
        return FALSE;
    }
    LOGI(L"depth: depth map of '%ls' with %ls", path_filename(image), depth_model(j->model)->name);
    ui_on_status();
    return TRUE;
}

void depth_cancel(void)
{
    if (g_job) SetEvent(g_job->cancel);
}

void depth_get(DepthState *out)
{
    AcquireSRWLockShared(&g_lock);
    *out = g_state;
    ReleaseSRWLockShared(&g_lock);
}

void depth_auto(const wchar_t *id)
{
    WallpaperEntry *e = id && id[0] ? config_find(&g_app.cfg, id) : NULL;
    /* pictures only: a video takes minutes, so it waits for its own button */
    if (g_app.cfg.s.depthAll && e && e->type == WP_IMAGE && depth_can_cool(e) && !(e->flags & WPFLAG_NOCOOL) && depth_ready()) start(id, 1);
}

void depth_auto_all(BOOL fetchMissing)
{
    if (!g_app.cfg.s.depthAll) return;
    if (!depth_ready()) {                       /* the user just switched the setting on: that is the go-ahead to download */
        if (fetchMissing) start(L"", 1);
        return;
    }
    depth_auto(g_app.cfg.defaultWallpaper);
    for (int i = 0; i < g_app.cfg.assignCount; i++) depth_auto(g_app.cfg.assign[i].wallpaperId);
}

/* The job succeeded: the entry becomes the generated page (or, redone with another model, simply reloads). */
static BOOL convert(DepthJob *j, wchar_t *text, size_t cap)
{
    WallpaperEntry *e = config_find(&g_app.cfg, j->id);
    wchar_t page[64];
    if (!e) return TRUE;                                   /* removed meanwhile: nothing to convert */
    model_name(j->model, L"index", L".html", page, SP_COUNTOF(page));
    if (e->flags & WPFLAG_DEPTH) {                         /* redone with another model: its own page */
        path_join(e->path, SP_COUNTOF(e->path), j->dir, page);
        str_printf(text, cap, L"'%ls' now uses %ls.", e->name, depth_model(j->model)->name);
        app_save_config();
        ui_on_config_changed();
        ui_on_customise_changed();
        return TRUE;
    }
    if (e->type != (j->video ? WP_VIDEO : WP_IMAGE)) return TRUE;   /* changed meanwhile */
    str_copy(e->thumb, SP_COUNTOF(e->thumb), e->path);    /* the original stays the library thumbnail and the way back */
    path_join(e->path, SP_COUNTOF(e->path), j->dir, page);
    e->type = WP_HTML;
    e->format = WPF_LIVELY;
    e->flags = (e->flags | WPFLAG_DEPTH | (j->video ? WPFLAG_DEPTHVIDEO : 0)) & ~WPFLAG_NOCOOL;
    str_printf(text, cap, L"'%ls' is now interactive.", e->name);
    app_save_config();
    ui_on_config_changed();
    ui_on_customise_changed();
    return TRUE;
}

void depth_on_event(WPARAM wp, LPARAM lp)
{
    DepthJob *j = (DepthJob *)lp;
    if (wp == 3) {                                 /* cached Real-ESRGAN frame progress */
        int done = (int)(lp & 0xffff), total = (int)((lp >> 16) & 0xffff);
        if (!g_job || g_job->fetchKind != 3 || total <= 0) return;
        AcquireSRWLockExclusive(&g_lock);
        g_state.percent = SP_MIN(99, done * 100 / total);
        str_printf(g_state.text, SP_COUNTOF(g_state.text), L"Preprocessing Real-ESRGAN video… %d of %d", done, total);
        ReleaseSRWLockExclusive(&g_lock);
        ui_on_status();
        return;
    }
    if (wp == 2) {                                 /* the child's frame count */
        int done = (int)(lp & 0xffff), total = (int)((lp >> 16) & 0xffff);
        if (!g_job || total <= 0) return;
        AcquireSRWLockExclusive(&g_lock);
        g_state.percent = SP_MIN(100, done * 100 / total);
        str_printf(g_state.text, SP_COUNTOF(g_state.text), L"Finding the depth of every frame… %d of %d", done, total);
        ReleaseSRWLockExclusive(&g_lock);
        ui_on_status();
        return;
    }
    if (!wp || !j || j != g_job) {                 /* progress: repaint */
        ui_on_status();
        return;
    }
    WaitForSingleObject(g_thread, INFINITE);       /* returns right after posting */
    CloseHandle(g_thread);
    g_thread = NULL;
    g_job = NULL;
    g_gen++;                                       /* new measurements */
    wchar_t text[400] = L"";
    int cachedVideo = j->fetchKind == 3;
    int ok = j->ok && (cachedVideo || !j->id[0] || convert(j, text, SP_COUNTOF(text)));
    int upscaleDownload = j->fetchKind == 2, adultDownload = j->fetchKind == 4;
    int stopped = !ok && WaitForSingleObject(j->cancel, 0) == WAIT_OBJECT_0;
    if (ok && j->outFile[0]) str_copy(text, SP_COUNTOF(text), L"The background now has depth.");
    else if (ok && j->fetchKind == 1) str_copy(text, SP_COUNTOF(text), L"Motion model is ready.");
    else if (ok && j->fetchKind == 2) str_copy(text, SP_COUNTOF(text), L"Upscaling model is ready.");
    else if (adultDownload) text[0] = 0;          /* the Store shows how it went */
    else if (ok && cachedVideo) {
        WallpaperEntry *e = config_find(&g_app.cfg, j->id);
        str_printf(text, SP_COUNTOF(text), L"Real-ESRGAN cache is ready for '%ls'.", e ? e->name : j->video ? L"the video" : L"the picture");
    }
    else if (ok && !j->id[0]) str_copy(text, SP_COUNTOF(text), L"Interactive images are ready.");
    if (!adultDownload) PostMessageW(g_app.shellWnd, WM_SP_STORE, 2, 0);   /* Store cards waiting for the job to end */
    if (adultDownload) adult_on_fetched(ok, stopped ? L"Cancelled." : j->error);
    else if (ok && text[0] && (!j->autoStart || !j->id[0])) app_notice(NOTICE_INFO, L"%ls", text);
    else if (!ok && !stopped) {
        LOGW(L"depth: failed: %ls", j->error);
        app_notice(NOTICE_ERROR, L"%ls", j->error[0] ? j->error : L"Making the wallpaper cooler failed.");
    }
    AcquireSRWLockExclusive(&g_lock);
    g_state.busy = 0;
    g_state.percent = -1;
    g_state.failed = !ok && !stopped;
    str_copy(g_state.text, SP_COUNTOF(g_state.text), g_state.failed ? j->error : L"");
    ReleaseSRWLockExclusive(&g_lock);
#ifndef _WIN32
    if (ok && cachedVideo) {                       /* screenplus-engine has no depth.c: it reads which file this is */
        wchar_t dir[SP_MAX_PATH], name[SP_ID_LEN + 8], note[SP_MAX_PATH];
        path_dirname(dir, SP_COUNTOF(dir), j->outFile);
        str_printf(name, SP_COUNTOF(name), L"%ls.txt", j->id);
        path_join(note, SP_COUNTOF(note), dir, name);
        char *u8 = utf8_from_wide(j->outFile, NULL);
        if (u8) write_file(note, u8, strlen(u8));
        free(u8);
    }
#endif
    CloseHandle(j->cancel);
    free(j);
    if (ok && upscaleDownload) app_apply_customise(); /* the saved Sharp setting can take effect now */
    if (ok && cachedVideo) app_restart_renderer();
    ui_on_status();
    ui_on_customise_changed();
    ui_on_config_changed();
    if (ok) depth_auto_all(FALSE);                 /* the setting is on: the next picture waiting for its turn */
    depth_upscale_video_auto();
}

void depth_revert(const wchar_t *id)
{
    WallpaperEntry *e = config_find(&g_app.cfg, id);
    wchar_t src[SP_MAX_PATH];
    if (!e || !(e->flags & WPFLAG_DEPTH)) return;
    int video = (e->flags & WPFLAG_DEPTHVIDEO) != 0;
    str_copy(src, SP_COUNTOF(src), e->thumb);
    if (!file_exists(src)) {                       /* the original moved away: the copy next to the depth */
        wchar_t dir[SP_MAX_PATH], pat[SP_MAX_PATH];
        WIN32_FIND_DATAW fd;
        path_dirname(dir, SP_COUNTOF(dir), e->path);
        path_join(pat, SP_COUNTOF(pat), dir, video ? L"video.*" : L"image.*");
        HANDLE h = FindFirstFileW(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            path_join(src, SP_COUNTOF(src), dir, fd.cFileName);
            FindClose(h);
        }
    }
    if (!file_exists(src)) {
        app_notice(NOTICE_ERROR, L"The %ls of '%ls' is gone, so it can't go back.", video ? L"video" : L"picture", e->name);
        return;
    }
    str_copy(e->path, SP_COUNTOF(e->path), src);
    e->thumb[0] = 0;
    e->type = video ? WP_VIDEO : WP_IMAGE;
    e->format = WPF_PLAIN;
    e->flags = (e->flags & ~(WPFLAG_DEPTH | WPFLAG_DEPTHVIDEO)) | WPFLAG_NOCOOL;   /* the setting must not undo this choice */
    app_save_config();
    ui_on_config_changed();
    ui_on_customise_changed();
}

void depth_forget(const WallpaperEntry *e)
{
    wchar_t dir[SP_MAX_PATH];
    in_depth(dir, SP_COUNTOF(dir), e->id);
    if (dir_exists(dir)) library_discard(dir, TRUE);   /* its page, or the picture "Use plain image" went back to */
}

void depth_shutdown(void)
{
    if (!g_job) return;
    SetEvent(g_job->cancel);
    if (g_thread && WaitForSingleObject(g_thread, 10000) == WAIT_OBJECT_0) {
        CloseHandle(g_thread);
        CloseHandle(g_job->cancel);
        free(g_job);
    }
    g_thread = NULL;                               /* still running: process exit ends it */
    g_job = NULL;
}
