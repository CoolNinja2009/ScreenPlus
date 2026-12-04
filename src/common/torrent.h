/* Magnet links through rqbit, a pinned BitTorrent client with an HTTP API (torrent.c). */
#pragma once
#include "common.h"
#include "util.h"
#include "webfetch.h"

typedef struct TorrentInfo {
    wchar_t hash[41];               /* info hash, hex */
    wchar_t name[SP_NAME_LEN];      /* the torrent's name */
    wchar_t fileName[260];          /* its largest video file */
    int     file;                   /* that file's index, -1 none */
    int64_t size;
} TorrentInfo;

extern const UrlTool k_rqbit;
BOOL torrent_is_magnet(const wchar_t *link);                 /* "magnet:?..." */
BOOL torrent_tool(wchar_t *exe, size_t cap);                 /* verified rqbit in <data>\tools */
BOOL torrent_tool_install(FetchProgress cb, void *ctx, wchar_t *err, size_t errCap);
void torrent_set_role(const wchar_t *role);                  /* this process's pieces folder: <cache>\torrents\<role> */
/* The torrent's name and largest video (asks peers for its details: up to two minutes). */
BOOL torrent_inspect(const wchar_t *magnet, TorrentInfo *out, wchar_t *err, size_t errCap);
/* Adds it (that video only) and gives the address to read it from in byte ranges. Pair with torrent_close. */
BOOL torrent_open(const wchar_t *magnet, wchar_t *url, size_t cap, TorrentInfo *info, wchar_t *err, size_t errCap);
void torrent_close(const wchar_t *magnet);                   /* the last close deletes its pieces and stops rqbit */
void torrent_shutdown(void);
