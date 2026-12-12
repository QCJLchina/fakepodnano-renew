// SIM_INPUT_TEST=1: drive the real LVGL input path in the player and files views.
#include "ui_manager.h"
#include "player_service.h"
#include "music_order.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern int sim_next_count, sim_prev_count, sim_seek_count;
extern char sim_played_path[PLAYER_PATH_SIZE];
static lv_indev_data_t input;

static void check(bool ok, const char *message)
{
    if (ok) return;
    fprintf(stderr, "Input check failed: %s\n", message);
    exit(6);
}

static void tick(int n)
{
    while (n-- > 0) {
        lv_tick_inc(10);
        lv_timer_handler();
    }
}

static void drag(int x, int y, int dx = 0, int dy = 0)
{
    input.state = LV_INDEV_STATE_PRESSED;
    for (int i = 0; i <= 8; ++i) {
        input.point.x = x + dx * i / 8;
        input.point.y = y + dy * i / 8;
        tick(2);
    }
    input.state = LV_INDEV_STATE_RELEASED;
    tick(5);
}

static bool contains(lv_obj_t *obj, const char *text)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return false;
    if (lv_obj_check_type(obj, &lv_label_class) && strstr(lv_label_get_text(obj), text)) return true;
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(obj); ++i)
        if (contains(lv_obj_get_child(obj, i), text)) return true;
    return false;
}

static void check_player()
{
    ui_switch_view(UI_VIEW_PLAYER);
    player_status_t before, after;
    player_get_status(&before);
    drag(230, 401, 0, -135);  // pause button
    drag(135, 401, 100, 0);   // previous button
    drag(50, 26, 0, 95);      // home button
    drag(80, 330, 15, -90);   // progress bar
    drag(230, 145, 0, 210);   // leaves artwork
    drag(230, 145, 65, 65);   // ambiguous diagonal
    drag(230, 145, 0, 20);    // jitter
    player_get_status(&after);
    check(before.state == after.state && before.volume == after.volume &&
          ui_get_current_view() == UI_VIEW_PLAYER && !sim_next_count && !sim_prev_count && !sim_seek_count,
          "drag triggered a control");
    drag(80, 330, 145, 0);
    check(sim_seek_count == 1 && !sim_prev_count, "seek");
    drag(230, 180, 0, -85);
    player_get_status(&after);
    check(after.volume == before.volume + 5, "volume up");
    drag(230, 100, 0, 85);
    drag(260, 160, -90, 0);
    drag(160, 160, 90, 0);
    player_get_status(&after);
    check(after.volume == before.volume && sim_next_count == 1 && sim_prev_count == 1, "one action per swipe");
    drag(230, 401);
    player_get_status(&after);
    check(after.state == PLAYER_STATE_PAUSED, "playback button tap");
}

static void check_order()
{
    const char *names[] = {
        "1.flac", "2.flac", "02.flac", "10.flac", "１２.flac",
        "12345678901234567890123456789.flac", "123456789012345678901234567890.flac",
        "a.flac", "Album 2 - 2.mp3", "album 2 - 10.MP3", "ALBUM 10.mp3", "B.wav",
        "阿朵.flac", "陈奕迅.flac", "林俊杰.flac", "王菲.flac", "张学友.flac", "周杰伦.flac",
        "#1.flac", "☆.flac"
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        check(music_compare_names(names[i], names[i]) == 0, "name equality");
        for (size_t j = 0; j < i; ++j) {
            check(music_compare_names(names[j], names[i]) < 0 &&
                  music_compare_names(names[i], names[j]) > 0, names[i]);
        }
    }
    check(music_playable("歌名.FLAC") && !music_playable(".hidden.flac") &&
          !music_playable("cover.jpg"), "supported tracks");
}

static lv_obj_t *library_list(lv_obj_t *screen)
{
    lv_obj_t *body = lv_obj_get_child(screen, 0);
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(body); ++i) {
        lv_obj_t *obj = lv_obj_get_child(body, i);
        if (lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLLABLE) && lv_obj_get_child_cnt(obj) == 8)
            return obj; // seven recycled rows and one scroll extent
    }
    return nullptr;
}

static void check_page(lv_obj_t *list, int page)
{
    // Walk all rows in viewport-sized steps. The first page begins with 3 folders and 4 numbered songs.
    int size = page == 3 ? 57 : 100;
    for (int offset = 0; offset < size; offset += 5) {
        lv_obj_scroll_to_y(list, offset * 70, LV_ANIM_OFF);
        tick(3);
        for (int row = offset; row < size && row < offset + 5; ++row) {
            int number = page * 100 + row - 6;
            if (number < 1) continue;
            char expected[32];
            snprintf(expected, sizeof(expected), "Track %d -", number);
            lv_obj_t *slot = lv_obj_get_child(list, 1 + row % 7);
            check(contains(slot, expected) && lv_obj_get_y(slot) == row * 70, expected);
        }
    }
    lv_obj_scroll_to_y(list, 0, LV_ANIM_OFF);
    tick(4);
}

static void check_library()
{
    check_order();
    lv_obj_t *screen = lv_scr_act();
    lv_obj_t *list = library_list(screen);
    check(list != nullptr, "library list");
    check(contains(screen, "354 首") && contains(screen, "1 / 4"), "full count");
    check(contains(lv_obj_get_child(list, 1), "DSD") &&
          contains(lv_obj_get_child(list, 2), "欧美") &&
          contains(lv_obj_get_child(list, 3), "周杰伦") &&
          contains(lv_obj_get_child(list, 4), "00_"), "folders before files, pinyin order");
    drag(130, 330, 145, 0);
    check(!sim_played_path[0], "accidental horizontal drag on file");
    drag(170, 255);
    tick(30);
    check(contains(screen, "晴天"), "open folder");
    drag(60, 30);
    tick(40);
    check(contains(screen, "1 / 4"), "return to root");
    check_page(list, 0);
    for (int i = 0; i < 3; ++i) {
        drag(418, 30);
        tick(20);
        check_page(list, i + 1);
    }
    check(contains(screen, "4 / 4") && contains(screen, "Track 294"), "fourth page");
    drag(286, 30);
    tick(20);
    check(contains(screen, "3 / 4"), "previous page");
    check_page(list, 2);
    drag(418, 30);
    tick(20);
    drag(200, 385, 0, -260);
    tick(70);
    check(!sim_played_path[0] && !contains(screen, "Track 294"), "scroll without playback");
    lv_obj_scroll_to_y(list, 7000, LV_ANIM_OFF);
    tick(15);
    check(contains(screen, "Track 350"), "final row");
    input.state = LV_INDEV_STATE_PRESSED;
    input.point = {180, 415};
    tick(70);
    check(contains(screen, "特别加长版.flac"), "long press preview");
    input.state = LV_INDEV_STATE_RELEASED;
    tick(10);
    check(!sim_played_path[0], "long press started playback");
    drag(180, 415);
    check(strstr(sim_played_path, "/sdcard/Track 350 - ") != nullptr, "last track selected");
}

void sim_check_input(const char *view)
{
    static lv_indev_drv_t driver;
    lv_indev_drv_init(&driver);
    driver.type = LV_INDEV_TYPE_POINTER;
    driver.read_cb = [](lv_indev_drv_t *, lv_indev_data_t *data) { *data = input; };
    lv_indev_drv_register(&driver);
    lv_timer_set_period(driver.read_timer, 10);
    if (!strcmp(view, "player")) check_player();
    else if (!strcmp(view, "files")) check_library();
    else return;
    fprintf(stderr, "PASS input: %s\n", view);
}
