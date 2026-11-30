/* Pure view filtering checks: no window or GPU is created. */
#include "screenplus_bare.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    const char *text = "{\"wallpaper\":{\"id\":\"singularity-1\",\"name\":\"Singularity\",\"type\":\"html\","
                       "\"favourite\":true,\"collections\":\"test 3;Night\"}}";
    JVal *html = json_parse(text, strlen(text));
    assert(html);
    assert(sp_wallpaper_matches(html, "SING", 0, 0, NULL));
    assert(sp_wallpaper_matches(html, "-1", 3, 0, NULL));
    assert(!sp_wallpaper_matches(html, "pond", 0, 0, NULL));
    assert(!sp_wallpaper_matches(html, "", 1, 0, NULL));
    assert(sp_wallpaper_matches(html, "", 0, 1, NULL));
    assert(sp_wallpaper_matches(html, "", 0, 2, "Night"));
    assert(!sp_wallpaper_matches(html, "", 0, 2, "Nigh"));
    assert(!sp_wallpaper_matches(NULL, "", 0, 0, NULL));
    json_free(html);

    /* the library selection */
    static SpView v;
    sp_select_set(&v, "a", true);
    sp_select_set(&v, "b", true);
    sp_select_set(&v, "a", true);                  /* twice: still once */
    assert(v.sel_n == 2 && sp_selected(&v, "a") && sp_selected(&v, "b"));
    sp_select_set(&v, "a", false);
    assert(v.sel_n == 1 && !sp_selected(&v, "a") && sp_selected(&v, "b"));
    sp_select_clear(&v);
    assert(v.sel_n == 0);
    /* a rectangle over the second and third of a row of three cards (100 wide, 20 apart) */
    BareRect cards[4] = { { 0, 0, 100, 60 }, { 120, 0, 100, 60 }, { 240, 0, 100, 60 }, { 0, 0, 0, 0 } };
    const char *ids[4] = { "c1", "c2", "c3", "hidden" };
    sp_select_rect(&v, cards, ids, 4, (BareVec2){ 330, 50 }, (BareVec2){ 110, 10 });   /* dragged up and left */
    assert(v.sel_n == 2 && sp_selected(&v, "c2") && sp_selected(&v, "c3") && !sp_selected(&v, "c1"));
    sp_select_rect(&v, cards, ids, 4, (BareVec2){ 105, 0 }, (BareVec2){ 115, 70 });     /* only the gap */
    assert(v.sel_n == 0);
    /* Ctrl held when it began: what was picked stays */
    snprintf(v.sel_before[0], sizeof v.sel_before[0], "c1");
    v.sel_before_n = 1;
    sp_select_rect(&v, cards, ids, 4, (BareVec2){ 250, 0 }, (BareVec2){ 260, 10 });
    assert(v.sel_n == 2 && sp_selected(&v, "c1") && sp_selected(&v, "c3"));
    return 0;
}
