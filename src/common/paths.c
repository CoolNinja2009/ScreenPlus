#include "paths.h"
#include "util.h"
#ifdef _WIN32
#include <shlobj.h>
#include <appmodel.h>
#endif

static wchar_t g_root[SP_MAX_PATH], g_config[SP_MAX_PATH], g_backup[SP_MAX_PATH], g_logs[SP_MAX_PATH],
               g_crash[SP_MAX_PATH], g_cache[SP_MAX_PATH], g_webview[SP_MAX_PATH], g_exe[SP_MAX_PATH],
               g_exeDir[SP_MAX_PATH], g_downloads[SP_MAX_PATH], g_launch[SP_MAX_PATH], g_resDir[SP_MAX_PATH];
static BOOL g_packaged;

void paths_init(void)
{
    if (g_root[0]) return;
#ifdef _WIN32
    PWSTR local = NULL;
    wchar_t over[SP_MAX_PATH], env[SP_MAX_PATH];
    DWORD on = GetEnvironmentVariableW(L"SCREENPLUS_DATA_DIR", over, SP_COUNTOF(over));   /* portable / test override */
    DWORD le = GetEnvironmentVariableW(L"LOCALAPPDATA", env, SP_COUNTOF(env));   /* loads no shell DLLs at startup */
    wchar_t pfn[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1];
    UINT32 pfnLen = SP_COUNTOF(pfn);
    BOOL haveLocal = le > 0 && le < SP_COUNTOF(env) && dir_exists(env);
    g_packaged = GetCurrentPackageFamilyName(&pfnLen, pfn) == ERROR_SUCCESS;
    if (g_packaged && haveLocal) {
        str_printf(g_launch, SP_COUNTOF(g_launch), L"%ls\\Microsoft\\WindowsApps\\ScreenPlus.exe", env);
    }
    if (on > 0 && on < SP_COUNTOF(over)) {
        str_copy(g_root, SP_COUNTOF(g_root), over);
    } else if (g_packaged && haveLocal) {
        str_printf(g_root, SP_COUNTOF(g_root), L"%ls\\Packages\\%ls\\LocalCache\\Local\\%ls", env, pfn, SP_APP_ID);
    } else if (le > 0 && le < SP_COUNTOF(env) && dir_exists(env)) {
        path_join(g_root, SP_COUNTOF(g_root), env, SP_APP_ID);
    } else if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, KF_FLAG_CREATE, NULL, &local)) && local) {
        path_join(g_root, SP_COUNTOF(g_root), local, SP_APP_ID);
    } else {
        GetTempPathW(SP_COUNTOF(g_root), g_root);
        str_cat(g_root, SP_COUNTOF(g_root), SP_APP_ID);
    }
    CoTaskMemFree(local);
#else
    wchar_t over[SP_MAX_PATH], env[SP_MAX_PATH];
    DWORD on = GetEnvironmentVariableW(L"SCREENPLUS_DATA_DIR", over, SP_COUNTOF(over));
    if (on > 0 && on < SP_COUNTOF(over)) {
        str_copy(g_root, SP_COUNTOF(g_root), over);
#ifdef __APPLE__
    } else if (GetEnvironmentVariableW(L"HOME", env, SP_COUNTOF(env))) {
        path_join(g_root, SP_COUNTOF(g_root), env, L"Library/Application Support/ScreenPlus");
#endif
    } else {
        DWORD xd = GetEnvironmentVariableW(L"XDG_DATA_HOME", env, SP_COUNTOF(env));
        if (xd > 0 && xd < SP_COUNTOF(env)) {
            path_join(g_root, SP_COUNTOF(g_root), env, L"screenplus");
        } else {
            GetEnvironmentVariableW(L"HOME", env, SP_COUNTOF(env));
            path_join(g_root, SP_COUNTOF(g_root), env, L".local/share/screenplus");
        }
    }
#endif
    path_join(g_config, SP_COUNTOF(g_config), g_root, L"config.ini");
    path_join(g_backup, SP_COUNTOF(g_backup), g_root, L"config.bak");
    path_join(g_logs, SP_COUNTOF(g_logs), g_root, L"logs");
    path_join(g_crash, SP_COUNTOF(g_crash), g_logs, L"crash");
    path_join(g_cache, SP_COUNTOF(g_cache), g_root, L"cache");
    path_join(g_webview, SP_COUNTOF(g_webview), g_root, L"WebView2");
    path_join(g_downloads, SP_COUNTOF(g_downloads), g_root, L"downloads");
    dir_create_recursive(g_logs);
    dir_create_recursive(g_cache);

    DWORD n = GetModuleFileNameW(NULL, g_exe, SP_COUNTOF(g_exe));
    if (n == 0 || n >= SP_COUNTOF(g_exe)) g_exe[0] = 0;
    path_dirname(g_exeDir, SP_COUNTOF(g_exeDir), g_exe);
    str_copy(g_resDir, SP_COUNTOF(g_resDir), g_exeDir);
#ifdef __APPLE__
    static const wchar_t tail[] = L"/Contents/MacOS";
    size_t len = wcslen(g_exeDir), t = SP_COUNTOF(tail) - 1;
    if (len > t && !wcscmp(g_exeDir + len - t, tail)) {
        wchar_t res[SP_MAX_PATH];
        str_copy(res, SP_COUNTOF(res), g_exeDir);
        res[len - t] = 0;
        str_cat(res, SP_COUNTOF(res), L"/Contents/Resources");
        if (dir_exists(res)) str_copy(g_resDir, SP_COUNTOF(g_resDir), res);
    }
#endif
}

const wchar_t *paths_root(void)          { return g_root; }
const wchar_t *paths_config(void)        { return g_config; }
const wchar_t *paths_config_backup(void) { return g_backup; }
const wchar_t *paths_logs(void)          { return g_logs; }
const wchar_t *paths_crash(void)         { return g_crash; }
const wchar_t *paths_cache(void)         { return g_cache; }
const wchar_t *paths_webview(void)       { return g_webview; }
const wchar_t *paths_downloads(void)     { return g_downloads; }
const wchar_t *paths_exe(void)           { return g_exe; }
const wchar_t *paths_exe_dir(void)       { return g_exeDir; }
const wchar_t *paths_resource_dir(void)  { return g_resDir; }
BOOL paths_packaged(void)                { return g_packaged; }
const wchar_t *paths_launch_exe(void)    { return g_launch[0] ? g_launch : g_exe; }
