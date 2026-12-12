/* TF 卡音乐库。分批读取目录，固定页缓存放在 PSRAM，LVGL 只维护可见行。 */
#include "ui_view_files.h"
#include "ui_manager.h"
#include "ui_theme.h"
#include "player_service.h"
#include "music_order.h"
#include <algorithm>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "FILES";
static constexpr char FILE_ROOT[] = "/sdcard";
static constexpr int ROW_W = 424, ROW_H = 62, ROW_STEP = 70;
static constexpr int CACHE_ROWS = 7, PAGE_SIZE = 100;
static_assert(PAGE_SIZE * ROW_STEP < LV_COORD_MAX, "Page exceeds LVGL coordinates");
static_assert(CACHE_ROWS * ROW_STEP >= 366 + ROW_STEP, "Need two partially visible rows");

struct Entry {
    char name[sizeof(dirent::d_name)];
    bool folder;
    char detail[32];
};
struct Row {
    lv_obj_t *box, *tile, *folder, *ext, *name, *detail, *action;
    int index;
};

static lv_obj_t *s_screen, *s_list, *s_end, *s_path_label, *s_back, *s_status;
static lv_obj_t *s_prev, *s_next, *s_page_label, *s_total, *s_preview;
static char s_path[PLAYER_PATH_SIZE] = "/sdcard";
static Row rows[CACHE_ROWS];
static Entry *entries;
static int page, folders, tracks, count;
static int filled, detail_index, detail_count;
static Entry *ordered[PAGE_SIZE];
static Entry boundary;
static bool backwards;
static int scanned_folders, scanned_tracks;
static DIR *directory;
static lv_timer_t *timer;
enum class Phase { Load, Details, Idle };
static Phase phase = Phase::Idle;

static void show(lv_obj_t *obj, bool visible)
{
    if (visible) lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

static bool make_path(char (&out)[PLAYER_PATH_SIZE], const char *name)
{
    int len = snprintf(out, sizeof(out), "%s/%s", s_path, name);
    return len > 0 && (size_t)len < sizeof(out);
}

static void ext_upper(const char *name, char *out, size_t out_len)
{
    out[0] = '\0';
    const char *dot = strrchr(name, '.');
    if (!dot) return;
    snprintf(out, out_len, "%s", dot + 1);
    for (char *p = out; *p; p++) *p = (char)toupper((unsigned char)*p);
}

static void fmt_size(uint64_t bytes, char *out, size_t out_len)
{
    if (bytes >= (uint64_t)1024 * 1024) {
        snprintf(out, out_len, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else {
        snprintf(out, out_len, "%u KB", (unsigned)((bytes + 1023) / 1024));
    }
}

/** 纯色圆角底板（本页用于 34x34 图标位；不走渐变） */
static lv_obj_t* flat_tile(lv_obj_t *parent, int x, int y, int size, int radius, lv_color_t bg)
{
    lv_obj_t *t = lv_obj_create(parent);
    lv_obj_remove_style_all(t);
    lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(t, size, size);
    lv_obj_set_pos(t, x, y);
    lv_obj_set_style_bg_color(t, bg, 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_50, 0);
    lv_obj_set_style_radius(t, radius, 0);
    lv_obj_set_style_border_width(t, 0, 0);
    lv_obj_set_style_pad_all(t, 0, 0);
    return t;
}

static void stop_scan()
{
    if (directory) closedir(directory);
    directory = nullptr;
    phase = Phase::Idle;
    lv_timer_pause(timer);
}

static void status(const char *message)
{
    lv_label_set_text(s_status, message);
    show(s_status, *message != 0);
}

static void scan_error(const char *message)
{
    stop_scan();
    status(message);
    ESP_LOGW(TAG, "%s: %s", s_path, message);
}

static void set_row(Row &r, int index)
{
    if (r.index == index) return;
    r.index = index;
    show(r.box, index >= 0);
    if (index < 0) return;
    const Entry &item = *ordered[index];
    lv_obj_set_y(r.box, index * ROW_STEP);
    show(r.folder, item.folder);
    show(r.ext, !item.folder);
    if (!item.folder) {
        char ext[8];
        ext_upper(item.name, ext, sizeof(ext));
        lv_label_set_text(r.ext, ext);
    }
    lv_obj_set_style_bg_color(r.tile, item.folder ? UI_COL_FILES_BG : UI_COL_ACCENT_SOFT, 0);
    lv_label_set_text(r.name, item.name);
    lv_label_set_text(r.detail, item.detail);
    lv_label_set_text(r.action, item.folder ? LV_SYMBOL_RIGHT : LV_SYMBOL_PLAY);
}

static void render_rows(lv_event_t *)
{
    if (!count) return;
    int first = LV_MAX(0, lv_obj_get_scroll_y(s_list) / ROW_STEP);
    first = LV_MIN(first, LV_MAX(0, count - CACHE_ROWS));
    for (int i = first; i < first + CACHE_ROWS; ++i)
        set_row(rows[i % CACHE_ROWS], i < count ? i : -1);
}

static void update_header()
{
    int pages = (folders + tracks + PAGE_SIZE - 1) / PAGE_SIZE;
    show(s_prev, pages > 1);
    show(s_next, pages > 1);
    show(s_page_label, pages > 1);
    lv_label_set_text_fmt(s_page_label, "%d / %d", page + 1, pages);
    lv_label_set_text_fmt(s_total, "%d 首", tracks);
    lv_obj_set_style_opa(s_prev, page ? LV_OPA_COVER : LV_OPA_30, 0);
    lv_obj_set_style_opa(s_next, page + 1 < pages ? LV_OPA_COVER : LV_OPA_30, 0);
}

// 保留当前边界之后最靠前的 100 项。向前翻页时反向取边界之前的 100 项。
// 只移动指针，避免为整张卡建立索引或搬动长文件名。
static int compare_item(bool folder, const char *name, const Entry &other)
{
    if (folder != other.folder) return folder ? -1 : 1;
    return music_compare_names(name, other.name);
}

static bool page_less(const Entry *a, const Entry *b)
{
    const int cmp = compare_item(a->folder, a->name, *b);
    return backwards ? cmp > 0 : cmp < 0;
}

static void consider_entry(bool folder, const char *name)
{
    if (boundary.name[0]) {
        const int cmp = compare_item(folder, name, boundary);
        if (backwards ? cmp >= 0 : cmp <= 0) return;
    }
    Entry *item;
    if (filled < PAGE_SIZE) {
        item = &entries[filled];
        ordered[filled++] = item;
    } else {
        const int cmp = compare_item(folder, name, *ordered[0]);
        if (backwards ? cmp <= 0 : cmp >= 0) return;
        std::pop_heap(ordered, ordered + filled, page_less);
        item = ordered[filled - 1];
    }
    strcpy(item->name, name);
    item->folder = folder;
    char full[PLAYER_PATH_SIZE];
    struct stat st;
    if (!folder && make_path(full, name) && stat(full, &st) == 0)
        fmt_size(st.st_size, item->detail, sizeof(item->detail));
    else strcpy(item->detail, folder ? "文件夹" : "音频文件");
    std::push_heap(ordered, ordered + filled, page_less);
}

static void page_ready()
{
    closedir(directory);
    directory = nullptr;
    std::sort_heap(ordered, ordered + filled, page_less);
    if (backwards) std::reverse(ordered, ordered + filled);
    count = filled;
    phase = Phase::Details;
    detail_index = 0;
    status("");
    lv_obj_set_y(s_end, (count - 1) * ROW_STEP + ROW_H - 1);
    render_rows(nullptr);
    show(s_list, true);
    ESP_LOGI(TAG, "%s folders=%d tracks=%d page=%d range=%d-%d rows=%d", s_path,
             folders, tracks, page + 1, page * PAGE_SIZE + 1, page * PAGE_SIZE + count, CACHE_ROWS);
}

// 子目录曲目数在当前页可操作后分批补齐，不在滚动回调内访问 TF 卡。
static void read_detail()
{
    if (detail_index >= count || !ordered[detail_index]->folder) {
        stop_scan();
        return;
    }
    Entry &item = *ordered[detail_index];
    if (!directory) {
        char full[PLAYER_PATH_SIZE];
        directory = make_path(full, item.name) ? opendir(full) : nullptr;
        detail_count = 0;
        if (!directory) {
            ++detail_index;
            return;
        }
    }
    errno = 0;
    dirent *e = readdir(directory);
    if (e) {
        if (e->d_name[0] != '.' && e->d_type != DT_DIR && music_playable(e->d_name)) ++detail_count;
        return;
    }
    if (!errno) {
        snprintf(item.detail, sizeof(item.detail), "%d 首曲目", detail_count);
        Row &r = rows[detail_index % CACHE_ROWS];
        if (r.index == detail_index) lv_label_set_text(r.detail, item.detail);
    }
    closedir(directory);
    directory = nullptr;
    ++detail_index;
}

// 在读目录时同时统计总数和筛选全局排序后的当前页。
// 每批限制时间和条数，目录再大也不按总曲目数分配内存。
static void scan_tick(lv_timer_t *)
{
    const uint32_t start = lv_tick_get();
    for (int i = 0; i < 64 && lv_tick_elaps(start) < 6 && phase != Phase::Idle; ++i) {
        if (phase == Phase::Details) {
            read_detail();
            continue;
        }
        errno = 0;
        dirent *e = readdir(directory);
        if (!e) {
            if (errno) return scan_error("读取失败，请重新进入目录");
            if (boundary.name[0] && (scanned_folders != folders || scanned_tracks != tracks))
                return scan_error("目录已变化，请重新进入");
            folders = scanned_folders;
            tracks = scanned_tracks;
            update_header();
            if (!folders && !tracks) {
                stop_scan();
                return status("空目录 / 没有可播放的音频");
            }
            if (filled != LV_MIN(PAGE_SIZE, folders + tracks - page * PAGE_SIZE))
                return scan_error("目录已变化，请重新进入");
            return page_ready();
        }
        if (e->d_name[0] == '.') continue;
        const bool folder = e->d_type == DT_DIR;
        if (!folder && !music_playable(e->d_name)) continue;
        if (folder) ++scanned_folders;
        else ++scanned_tracks;
        consider_entry(folder, e->d_name);
    }
}

static void load_page(int number, bool recount)
{
    stop_scan();
    backwards = !recount && number < page;
    if (recount) boundary.name[0] = 0;
    else boundary = *ordered[backwards ? 0 : count - 1];
    count = filled = scanned_folders = scanned_tracks = 0;
    lv_obj_scroll_to_y(s_list, 0, LV_ANIM_OFF);
    for (auto &r : rows) set_row(r, -1);
    show(s_list, false);
    show(s_preview, false);
    lv_label_set_text(s_path_label, s_path);
    lv_label_set_text(s_back, strcmp(s_path, FILE_ROOT) ? "上一级" : "桌面");
    page = number;
    if (recount) {
        folders = tracks = 0;
        show(s_prev, false);
        show(s_next, false);
        show(s_page_label, false);
        lv_label_set_text(s_total, "");
    } else update_header();
    if (!entries) entries = (Entry *)heap_caps_malloc(PAGE_SIZE * sizeof(Entry), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!entries) return scan_error("无法分配目录缓存，请重新进入");
    directory = opendir(s_path);
    if (!directory) return scan_error("无法打开目录，请检查 TF 卡");
    status("正在读取目录…");
    phase = Phase::Load;
    lv_timer_resume(timer);
    lv_timer_ready(timer);
}

static void page_click(lv_event_t *e)
{
    if (!count) return;
    int target = page + (lv_event_get_current_target(e) == s_prev ? -1 : 1);
    if (target >= 0 && target * PAGE_SIZE < folders + tracks) load_page(target, false);
}

static void leave_files(lv_event_t *)
{
    stop_scan();
    count = 0;
    heap_caps_free(entries);
    entries = nullptr;
}

static void back_click_cb(lv_event_t *)
{
    if (!strcmp(s_path, FILE_ROOT)) {
        ui_switch_view(UI_VIEW_HOME);
        return;
    }
    *strrchr(s_path, '/') = '\0';
    load_page(0, true);
}

static void row_event(lv_event_t *e)
{
    static int pressed_index = -1;
    static lv_point_t start;
    const auto code = lv_event_get_code(e);
    Row *r = (Row *)lv_event_get_user_data(e);
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        lv_indev_t *indev = lv_indev_get_act();
        if (!indev) return;
        lv_point_t p;
        lv_indev_get_point(indev, &p);
        if (code == LV_EVENT_PRESSED) {
            start = p;
            pressed_index = r->index;
        } else if (LV_ABS(p.x - start.x) > 12 || LV_ABS(p.y - start.y) > 12) {
            // 横向划动和滚动到列表边界时 LVGL 仍可能发送 SHORT_CLICKED。
            pressed_index = -1;
        }
        return;
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        show(s_preview, false);
        return;
    }
    if (code != LV_EVENT_SHORT_CLICKED && code != LV_EVENT_LONG_PRESSED) return;
    if (r->index < 0 || r->index >= count || r->index != pressed_index) return;
    Entry &item = *ordered[r->index];
    if (code == LV_EVENT_LONG_PRESSED) {
        lv_label_set_text(s_preview, item.name);
        show(s_preview, true);
        return;
    }
    char full[PLAYER_PATH_SIZE];
    if (!make_path(full, item.name)) {
        lv_label_set_text(s_path_label, "文件路径过长");
    } else if (item.folder) {
        strcpy(s_path, full);
        load_page(0, true);
    } else if (player_play(full) == ESP_OK) {
        ui_switch_view(UI_VIEW_PLAYER);
    } else lv_label_set_text(s_path_label, "无法播放此文件");
}

static void create_row(Row &r)
{
    r.box = ui_surface_create(s_list, 0, 0, ROW_W, ROW_H, 14);
    ui_press_feedback(r.box);
    lv_obj_add_event_cb(r.box, row_event, LV_EVENT_ALL, &r);
    r.tile = flat_tile(r.box, 14, 10, 42, 12, UI_COL_ACCENT_SOFT);
    r.folder = ui_icon_create(r.tile, 0, 0, &ui_icon_folder, UI_COL_FILES_FG);
    lv_obj_center(r.folder);
    r.ext = ui_label_create(r.tile, "", UI_FONT_TINY, UI_COL_ACCENT);
    lv_obj_center(r.ext);
    r.name = ui_label_create(r.box, "", UI_FONT_CJK_S, UI_COL_TEXT);
    lv_obj_set_size(r.name, ROW_W - 108, UI_FONT_CJK_S->line_height);
    lv_label_set_long_mode(r.name, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(r.name, 66, 9);
    r.detail = ui_label_create(r.box, "", UI_FONT_CJK_S, UI_COL_TEXT2);
    lv_obj_set_pos(r.detail, 66, 34);
    r.action = ui_label_create(r.box, "", UI_FONT_SM, UI_COL_ACCENT);
    lv_obj_align(r.action, LV_ALIGN_RIGHT_MID, -16, 0);
    set_row(r, -1);
}

static lv_obj_t *page_button(lv_obj_t *parent, int x, const char *symbol)
{
    lv_obj_t *btn = ui_pill_create(parent, x, 0, 44, 36, UI_COL_PILL, UI_COL_PILL);
    ui_press_feedback(btn);
    lv_obj_center(ui_label_create(btn, symbol, UI_FONT_SM, UI_COL_ACCENT));
    lv_obj_add_event_cb(btn, page_click, LV_EVENT_SHORT_CLICKED, nullptr);
    return btn;
}

lv_obj_t* ui_view_files_create(void)
{
    s_screen = ui_screen_create();
    lv_obj_t *body = ui_page_create(s_screen);
    lv_obj_t *nav = ui_nav_header_create(body, 14, "桌面", "TF 卡音乐库", back_click_cb, nullptr);
    s_back = lv_obj_get_child(lv_obj_get_child(nav, 0), 1);
    s_prev = page_button(body, 246, LV_SYMBOL_LEFT);
    s_next = page_button(body, 380, LV_SYMBOL_RIGHT);
    s_page_label = ui_label_create(body, "", UI_FONT_SM, UI_COL_TEXT);
    lv_obj_set_width(s_page_label, 90);
    lv_obj_set_style_text_align(s_page_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(s_page_label, 290, 10);

    lv_obj_t *pre = ui_label_create(body, "路径:", UI_FONT_CJK_S, UI_COL_TEXT2);
    lv_obj_set_pos(pre, 0, 44);
    s_path_label = ui_label_create(body, FILE_ROOT, UI_FONT_CJK_S, UI_COL_ACCENT);
    lv_obj_set_size(s_path_label, ROW_W - 140, UI_FONT_CJK_S->line_height);
    lv_label_set_long_mode(s_path_label, LV_LABEL_LONG_DOT);
    lv_obj_align_to(s_path_label, pre, LV_ALIGN_OUT_RIGHT_MID, 6, 0);
    s_total = ui_label_create(body, "", UI_FONT_CJK_S, UI_COL_TEXT2);
    lv_obj_align(s_total, LV_ALIGN_TOP_RIGHT, -2, 44);

    s_status = ui_label_create(body, "", UI_FONT_CJK_S, UI_COL_TEXT2);
    lv_obj_center(s_status);
    s_list = ui_scroll_column_create(body, 0, 70, ROW_W, 362, 0);
    lv_obj_set_layout(s_list, 0);  // 行使用绝对坐标，不参与 flex 布局。
    lv_obj_clear_flag(s_list, LV_OBJ_FLAG_SCROLL_ELASTIC);
    // 透明定位点决定完整滚动范围，回收行时滚动条长度不变。
    s_end = lv_obj_create(s_list);
    lv_obj_remove_style_all(s_end);
    lv_obj_clear_flag(s_end, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_end, 1, 1);
    for (auto &r : rows) create_row(r);
    lv_obj_add_event_cb(s_list, render_rows, LV_EVENT_SCROLL, nullptr);

    s_preview = ui_label_create(body, "", UI_FONT_CJK_M, UI_COL_TEXT);
    lv_label_set_long_mode(s_preview, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_preview, ROW_W - 12);
    lv_obj_set_style_bg_color(s_preview, UI_COL_CARD_BOT, 0);
    lv_obj_set_style_bg_opa(s_preview, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_preview, 16, 0);
    lv_obj_set_style_pad_all(s_preview, 16, 0);
    lv_obj_center(s_preview);
    show(s_preview, false);
    ui_gesture_hint_create(s_screen);
    timer = lv_timer_create(scan_tick, 10, nullptr);
    lv_timer_pause(timer);
    lv_obj_add_event_cb(s_screen, leave_files, LV_EVENT_SCREEN_UNLOADED, nullptr);
    return s_screen;
}

void ui_view_files_enter(void)
{
    strcpy(s_path, FILE_ROOT);
    load_page(0, true);
}

void ui_view_files_update(void) {}
