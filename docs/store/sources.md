# Store sources

The Store (`src/app/store.c`) merges these sites into one feed. Each one is an entry in `src/app/store_sources.c`
with a listing/search address per filter, a card parser, an optional wallpaper-page parser, and preview and file
addresses. MotionBGS is mapped in detail in [motionbgs.md](motionbgs.md). Sites whose Download opens their page
are explained in [sites-without-one-click-download.md](sites-without-one-click-download.md). Checked 2026-10-27
(DesktopHut 2026-10-28).

| Site | Kind | Latest / search / category | Filters on the site | Preview | Download |
| --- | --- | --- | --- | --- | --- |
| MotionBGS | live | `/hx2/latest/<n>/`, `/search?q=&page=`, `/tag:<tag>/<n>/` (a search naming a tag redirects there), `/4k/<n>/` | 4K listing | `/i/c/364x205/media/<id>/<poster>.webp` | `/dl/<4k\|hd>/<id>/` from its page |
| Lively | live | `/live-wallpapers/[<category>/]<n>/` (36 a page; no search: cards carry `data-search` keywords) | categories, `4k` | `cdn…/library/<slug>-320\|640.webp` | `cdn.livelywallpaper.app/wallpapers/<slug>/download.mp4` (size on the card) |
| MoeWalls | live | `/page/<n>/`, `/page/<n>/?s=`, `/category/<slug>/page/<n>/` (16 a page) | none (resolution on each card) | `…-thumb-364x205.jpg` / `728x410` | opens the page |
| wallsflow | live | `/live-wallpapers/[<category>/]page/<n>/`, `index.php?do=search&subaction=search&story=&search_start=<n>` (9 a page) | none (resolution and size on its page) | `cloud.wallsflow.com/posts/…/thumbs/….webp` | opens the page |
| DesktopHut | live | `/?page=<n>` (29 a page), `/search/<words>?page=<n>` (`%20` between words), `/category/<slug>?page=<n>` (17 a page); a search with no (more) results says "No matches for" in its h1 and shows popular cards, which are dropped | none (resolution on each card) | `/images/<image>.webp` (480x270; `.jpg` on older uploads) | `/files/<image stem>.mp4` (newer) or `/files/<10 digits>.mp4` (older), from its page's own Download button (resolution and size from its text); web wallpapers (`WEB` badge, a `.zip`) are left out |
| Wallhaven | still | `api/v1/search?q=&categories=&purity=100&sorting=&atleast=&ratios=landscape&page=` (JSON, 24 a page) | everything; safe for work forced (`purity=100`, `"sfw"` checked) | `thumbs.original` | `w.wallhaven.cc/full/<id[0..1]>/wallhaven-<id>.<ext>` |
| 4K Wallpapers | still | `/?page=<n>`, `/most-popular-4k-wallpapers/?page=<n>` (Popular / Most downloaded), `/<category>/?page=<n>` (24 a page), `/search/?q=<words>` (lower case, `-` between words, a typed `-` becomes `–`; one page of 24; no results: `class="search-none"`) | categories (City searched) | `/images/walls/thumbs/<id>.<jpg\|jpeg\|png>` (the card's own, 400x225) / `thumbs_2t` (800x450) | the page's "Download Original" link, `/images/wallpapers/<slug>-<w>x<h>-<id>.<jpg\|png>` (sent as `binary/data`) |

- **Common categories** (Anime, Games, Nature, Cars, Space, Animals, Fantasy, City, Abstract, Movies & TV, Sport,
  Technology, Minimal) map to each site's own category where it has one. Otherwise the site searches the
  category's word, unless something was typed: few sites can combine both, so the typed words win.
- **4K Wallpapers** gets the agent `Screen+` (`webfetch.c` `honest_host`): its Cloudflare answers WinHTTP posing as Chrome
  with 403 on every address (2026-11-23), yet serves an honest agent. curl on Linux passes as Chrome.
- **Resolution** goes to the sites that filter by it (Wallhaven, MotionBGS's 4K listing; 4K Wallpapers' cards carry 8K/5K from their keywords); the Store
  hides known smaller cards from the rest. Sites whose best is below the filter (5K and 8K are Wallhaven
  and 4K Wallpapers only) aren't asked.
- **Sort** (Best match, Latest, Popular, Most downloaded) goes to Wallhaven (Popular and Most downloaded also to 4K Wallpapers' popular listing); the others keep their own
  order, which is newest first.
- **Copies:** each preview's 64-bit difference hash, taken from its centre 16:9 crop, decides. Hashes within 5
  bits, or within 12 bits when the titles share half their words, of the same kind (live or still) are one
  wallpaper. The copy with more pixels, then the larger file, stays.
- **Bot walls:** six use Cloudflare only as a CDN with its passive script, and DesktopHut is plain nginx, so WinHTTP
  gets the real pages.
  mylivewallpapers.com sits behind a Sucuri JavaScript challenge and is left out.
