/* X11 desktops (XFCE, MATE, Cinnamon, LXQt, i3...): displays from `xrandr --query`. The wallpaper itself is
 * screenplus-engine's desktop-type window per display (engine_gtk.c). */
#include "desktop.h"
#include "../common/util.h"
#include "../common/edid.h"

int x11_monitors(MonitorInfo *out, int max)
{
    static char text[65536];
    const char *argv[] = { "xrandr", "--query", NULL };
    if (sp_run(argv, text, sizeof text)) return 0;
    int n = 0;
    MonitorInfo *cur = NULL;
    for (char *line = text, *next; line && *line && n <= max; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char name[64], rest[256];
        int w, h, x, y;
        if (line[0] != ' ' && sscanf(line, "%63s connected %255[^\n]", name, rest) == 2) {
            cur = NULL;
            char *geo = rest;
            int primary = !strncmp(geo, "primary ", 8);
            if (primary) geo += 8;
            if (n >= max || sscanf(geo, "%dx%d+%d+%d", &w, &h, &x, &y) != 4 || w <= 0 || h <= 0) continue;  /* off */
            MonitorInfo *o = &out[n];
            memset(o, 0, sizeof *o);
            for (int i = 0; name[i] && i < (int)SP_COUNTOF(o->id) - 1; i++) o->id[i] = (wchar_t)(unsigned char)name[i];
            str_copy(o->oldId, SP_COUNTOF(o->oldId), o->id);              /* the output, DP-1 */
            str_copy(o->name, SP_COUNTOF(o->name), o->id);
            edid_id_for_connector(name, o->id, SP_COUNTOF(o->id));
            o->rect.left = x;
            o->rect.top = y;
            o->rect.right = x + w;
            o->rect.bottom = y + h;
            o->work = o->rect;
            o->dpi = 96;
            o->refreshHz = 60;
            o->primary = primary;
            o->index = n + 1;
            cur = o;
            n++;
        } else if (line[0] != ' ') {
            cur = NULL;
        } else if (cur && strchr(line, '*')) {           /* the current mode's line: "1920x1080 60.00*+ 50.00" */
            for (char *p = line; (p = strchr(p, '*')); p++) {
                char *b = p;
                while (b > line && b[-1] != ' ') b--;
                double hz = atof(b);
                if (hz > 0) cur->refreshHz = (UINT)(hz + 0.5);
                break;
            }
        }
    }
    int primary = -1;
    for (int i = 0; i < n; i++) if (out[i].primary) { primary = i; break; }
    if (primary < 0 && n) out[0].primary = 1;
    edid_dedupe(out, n);
    return n;
}
