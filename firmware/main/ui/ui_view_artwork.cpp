#include "ui_theme.h"
#include "album_art.h"
#include "player_service.h"
#include "esp_heap_caps.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static lv_img_dsc_t backdrop;
static lv_img_dsc_t sleeve;
static lv_img_dsc_t header;
static char current_path[PLAYER_PATH_SIZE];

static lv_color_t pixel(int r, int g, int b, int x, int y)
{
    static const uint8_t dither[4][4] = {{0,4,1,5},{6,2,7,3},{1,5,0,4},{7,3,6,2}};
    int n = dither[y & 3][x & 3];
    return lv_color_make(LV_MIN(255, r + n), LV_MIN(255, g + n / 2), LV_MIN(255, b + n));
}

static void fill_backdrop(bool sample_cover)
{
    auto *dst = (lv_color_t *)backdrop.data;
    if (!dst) return;
    int red = 83, green = 74, blue = 4;
    if (sample_cover) {
        int r = 0, g = 0, b = 0, weight = 0;
        for (int y = 4; y < UI_ART_SIZE; y += 12) {
            for (int x = 4; x < UI_ART_SIZE; x += 12) {
                lv_color_t c = lv_img_buf_get_px_color(&sleeve, x, y, UI_COL_BG);
                int cr = LV_COLOR_GET_R(c) * 8, cg = LV_COLOR_GET_G(c) * 4, cb = LV_COLOR_GET_B(c) * 8;
                int w = 8 + LV_MAX(cr, LV_MAX(cg, cb)) - LV_MIN(cr, LV_MIN(cg, cb));
                r += cr * w;
                g += cg * w;
                b += cb * w;
                weight += w;
            }
        }
        int scale = LV_MAX(72 * weight, LV_MAX(r, LV_MAX(g, b)));
        red = 95 * r / scale;
        green = 95 * g / scale;
        blue = 95 * b / scale;
    }
    for (int y = 0; y < UI_SCR_H; y++) {
        int t = y * 256 / UI_SCR_H;
        for (int x = 0; x < UI_SCR_W; x++) {
            int u = x * 256 / UI_SCR_W;
            int tint = (256 - t) * (280 - u / 2) / 256;
            int haze = LV_MAX(0, 256 - ((u - 170) * (u - 170) + (t - 276) * (t - 276)) / 112);
            int glow = LV_MAX(0, 210 - ((u - 155) * (u - 155) + (t + 47) * (t + 47)) / 56);
            int light = 18 + haze / 5 + glow / 7;
            *dst++ = pixel(light + red * tint / 256, light + green * tint / 256,
                           light + blue * tint / 256 - 6, x, y);
        }
    }
}

static int grain(unsigned x, unsigned y)
{
    unsigned n = x * 1779033703u + y * 271828183u;
    n = (n ^ (n >> 15)) * 2246822519u;
    return (n ^ (n >> 13)) & 255;
}

static void landscape()
{
    for (int x = 0; x < UI_ART_SIZE; x++) {
        int sun_x = x - 124;
        int far = 82 + 8 * sinf(x * .053f) + 5 * cosf(x * .11f) + 2 * sinf(x * .32f) + grain(x, 1) / 110;
        int mid = 98 + 14 * sinf(x * .032f - 1.5f) + 5 * sinf(x * .087f) + grain(x, 2) / 85;
        int near = 97 + x / 3 + 3 * sinf(x * .1f) - grain(x, 3) / 48;
        int right = 157 - x / 4 + 3 * sinf(x * .14f) - grain(x, 4) / 66;
        int bank = 167 + 21 * sinf(x * .025f - .25f) + 3 * cosf(x * .06f) - grain(x, 5) / 36;
        for (int y = 0; y < UI_ART_SIZE; y++) {
            int dy = y - 54;
            int d = sun_x * sun_x + dy * dy;
            int halo = LV_MAX(0, 65 - d / 112);
            int haze = grain(x, y) / 43 + y * 3 / 2;
            lv_color_t c = pixel(74 + haze + halo, 76 + haze + halo / 2, 57 + haze / 2, x, y);
            if (d < 28 * 28) c = pixel(255, 252 - y / 4, 207 - y / 2, x, y);
            if (y >= far) c = pixel(164 + y / 4, 141 + y / 5, 86 + y / 5, x, y);
            if (y >= mid) c = pixel(79 + y / 2, 74 + y / 2, 53 + y / 3, x, y);
            if (y >= 124) {
                int ripple = grain(x / 5, y);
                int reflection = LV_MAX(0, 60 - abs(sun_x + grain(y, 9) / 10 - 12) * 3);
                int light = ripple / 16 + reflection * (grain(y, 6) + ripple) / 168;
                c = pixel(229 - y + light, 220 - y + light, 140 - y / 2 + light / 2, x, y);
            }
            if (y >= right && y < 126 + x / 29) c = pixel(76, 79, 56, x, y);
            if (y >= near && y < 149 - x / 8) c = pixel(43, 52, 39, x, y);
            if (y >= bank) c = pixel(21, 29, 24, x, y);
            lv_img_buf_set_px_color(&sleeve, x, y, c);
        }
    }
}

static void compose(const lv_img_dsc_t *cover)
{
    if (!sleeve.data) return;
    if (!cover) landscape();
    const int n = UI_ART_SIZE;
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            if (cover) {
                int side = LV_MIN(cover->header.w, cover->header.h);
                int sx = (cover->header.w - side) / 2 + x * side / n;
                int sy = (cover->header.h - side) / 2 + y * side / n;
                lv_color_t c = lv_img_buf_get_px_color(cover, sx, sy, UI_COL_BG);
                lv_img_buf_set_px_color(&sleeve, x, y, c);
            }
            int dx = LV_MAX(0, 12 - LV_MIN(x, n - x - 1));
            int dy = LV_MAX(0, 12 - LV_MIN(y, n - y - 1));
            int a = LV_CLAMP(0, (156 - dx * dx - dy * dy) * 10, 255);
            lv_img_buf_set_px_alpha(&sleeve, x, y, a);
            int row = n - 1 - y;
            if (row < UI_REFLECTION_H) {
                int fade = UI_REFLECTION_H - row;
                lv_color_t c = lv_img_buf_get_px_color(&sleeve, x, y, UI_COL_BG);
                lv_img_buf_set_px_color(&sleeve, x, n + row, c);
                lv_img_buf_set_px_alpha(&sleeve, x, n + row, a * fade * fade / (4 * UI_REFLECTION_H * UI_REFLECTION_H));
            }
        }
    }
}

static void allocate_image(lv_img_dsc_t &img, int w, int h, lv_img_cf_t format)
{
    img.header.cf = format;
    img.header.w = w;
    img.header.h = h;
    img.data_size = w * h * (lv_img_cf_get_px_size(format) / 8);
    img.data = (const uint8_t *)heap_caps_malloc(img.data_size, MALLOC_CAP_SPIRAM);
}

void ui_backdrop_apply(lv_obj_t *screen)
{
    if (!backdrop.data) {
        allocate_image(backdrop, UI_SCR_W, UI_SCR_H, LV_IMG_CF_TRUE_COLOR);
        fill_backdrop(false);
    }
    if (backdrop.data) lv_obj_set_style_bg_img_src(screen, &backdrop, 0);
}

static void draw_header(lv_event_t *e)
{
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    if (ctx->clip_area->y1 >= (int)header.header.h) return;
    lv_draw_img_dsc_t dsc;
    lv_draw_img_dsc_init(&dsc);
    lv_area_t area = {0, 0, UI_SCR_W - 1, (lv_coord_t)(header.header.h - 1)};
    lv_draw_img(ctx, &dsc, &area, &header);
}

void ui_list_backdrop(lv_obj_t *screen)
{
    lv_obj_set_style_bg_img_src(screen, NULL, 0);
    lv_obj_set_style_bg_color(screen, UI_COL_LIST, 0);
    if (!header.data) {
        const int h = 58;
        allocate_image(header, UI_SCR_W, h, LV_IMG_CF_TRUE_COLOR);
        if (!header.data) return;
        auto *dst = (lv_color_t *)header.data;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < UI_SCR_W; x++) {
                int v = (h - y) * (540 - x) / 480;
                *dst++ = pixel(24 + v, 24 + v * 7 / 8, 16 + v / 6, x, y);
            }
        }
    }
    lv_obj_add_event_cb(screen, draw_header, LV_EVENT_DRAW_MAIN_END, NULL);
}

void ui_artwork_create(lv_obj_t *parent, int x, int y)
{
    if (!sleeve.data) {
        allocate_image(sleeve, UI_ART_SIZE, UI_ART_SIZE + UI_REFLECTION_H, LV_IMG_CF_TRUE_COLOR_ALPHA);
        if (sleeve.data) compose(NULL);
    }
    lv_obj_t *image = lv_img_create(parent);
    lv_img_set_src(image, sleeve.data ? &sleeve : &ui_icon_note32);
    lv_obj_set_pos(image, x, y);
    lv_obj_clear_flag(image, LV_OBJ_FLAG_CLICKABLE);
}

void ui_artwork_update(const char *path)
{
    if (!sleeve.data || !strcmp(current_path, path)) return;
    snprintf(current_path, sizeof(current_path), "%s", path);
    lv_img_dsc_t cover;
    bool has_cover = path[0] && strcmp(path, PLAYER_DEMO_PATH) && album_art_get(path, &cover);
    static bool showing_cover;
    if (has_cover || showing_cover) {
        compose(has_cover ? &cover : NULL);
        fill_backdrop(has_cover);
        lv_obj_invalidate(lv_scr_act());
    }
    showing_cover = has_cover;
}

void ui_track_labels(lv_obj_t *title, lv_obj_t *artist, const char *path)
{
    const char *base = strrchr(path, '/');
    char name[256];
    snprintf(name, sizeof(name), "%s", base ? base + 1 : path);
    char *dot = strrchr(name, '.');
    if (dot && dot != name) *dot = '\0';
    char *sep = strstr(name, " - ");
    const char *by = "未知艺术家";
    if (sep && sep != name && sep[3]) {
        *sep = '\0';
        by = sep + 3;
    }
    lv_label_set_text(title, name[0] ? name : "未知曲目");
    lv_label_set_text(artist, by);
}
