/**
 * FAKE_POD_NANO 专辑封面服务实现
 */

#include "album_art.h"
#include "player_service.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "tjpgd.h"

#define LODEPNG_NO_COMPILE_CPP
extern "C" {
#include "src/extra/libs/png/lodepng.h"
}

static const char *TAG = "ART";

static uint8_t *s_encoded = NULL;
static size_t s_encoded_len = 0;
static lv_color_t *s_pixels = NULL;     /* 解码后的像素（PSRAM） */
static lv_img_dsc_t s_dsc;              /* 返回给 LVGL 的描述符 */
static char s_path[PLAYER_PATH_SIZE] = {0};
static bool s_valid = false;

/* ---------------------------------------------------------------
 * 缓冲管理
 * --------------------------------------------------------------- */
static void free_encoded(void)
{
    if (s_encoded) { free(s_encoded); s_encoded = NULL; }
    s_encoded_len = 0;
}

void album_art_release(void)
{
    free_encoded();
    if (s_pixels) { heap_caps_free(s_pixels); s_pixels = NULL; }
    s_path[0] = 0;
    s_valid = false;
}

/* ---------------------------------------------------------------
 * FLAC：遍历 metadata block，type==6 为 PICTURE
 * --------------------------------------------------------------- */
static bool is_png(const uint8_t *data, size_t len)
{
    static const uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
    return len >= sizeof(signature) && memcmp(data, signature, sizeof(signature)) == 0;
}

static bool copy_picture(const uint8_t *data, size_t len)
{
    if (len < 2 || (!is_png(data, len) && !(data[0] == 0xff && data[1] == 0xd8))) return false;
    s_encoded = (uint8_t *)malloc(len);
    if (!s_encoded) return false;
    memcpy(s_encoded, data, len);
    s_encoded_len = len;
    return true;
}

static bool extract_flac(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;

    char magic[4];
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "fLaC", 4) != 0) {
        fclose(f);
        return false;
    }

    bool ok = false;
    for (int i = 0; i < 64 && !ok; i++) {
        uint8_t h[4];
        if (fread(h, 1, 4, f) != 4) break;
        bool last = (h[0] & 0x80) != 0;
        int type = h[0] & 0x7F;
        uint32_t len = ((uint32_t)h[1] << 16) | ((uint32_t)h[2] << 8) | h[3];
        if (len > (4u << 20)) break;

        if (type == 6 && len > 32) {
            uint8_t *blk = (uint8_t *)malloc(len);
            if (!blk) break;
            if (fread(blk, 1, len, f) == len) {
                uint32_t mime_len = ((uint32_t)blk[4] << 24) | ((uint32_t)blk[5] << 16) |
                                    ((uint32_t)blk[6] << 8) | blk[7];
                uint32_t off = 8 + mime_len;
                if (mime_len <= len - 12) {
                    uint32_t desc_len = ((uint32_t)blk[off] << 24) | ((uint32_t)blk[off + 1] << 16) |
                                        ((uint32_t)blk[off + 2] << 8) | blk[off + 3];
                    if (len - off >= 24 && desc_len <= len - off - 24) {
                        off += 20 + desc_len;
                        uint32_t data_len = ((uint32_t)blk[off] << 24) | ((uint32_t)blk[off + 1] << 16) |
                                            ((uint32_t)blk[off + 2] << 8) | blk[off + 3];
                        off += 4;
                        if (data_len <= len - off) ok = copy_picture(blk + off, data_len);
                    }
                }
            }
            free(blk);
        } else {
            if (fseek(f, (long)len, SEEK_CUR) != 0) break;
        }
        if (last) break;
    }

    fclose(f);
    return ok;
}

/* ---------------------------------------------------------------
 * ID3v2：找 APIC 帧
 * --------------------------------------------------------------- */
static uint32_t id3_syncsafe(const uint8_t *b)
{
    return ((uint32_t)(b[0] & 0x7F) << 21) | ((uint32_t)(b[1] & 0x7F) << 14) |
           ((uint32_t)(b[2] & 0x7F) << 7) | (b[3] & 0x7F);
}

static bool extract_id3(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;

    uint8_t hdr[10];
    if (fread(hdr, 1, 10, f) != 10 || memcmp(hdr, "ID3", 3) != 0) {
        fclose(f);
        return false;
    }
    uint8_t ver = hdr[3];
    uint32_t size = id3_syncsafe(hdr + 6);
    if (size == 0 || size > (4u << 20)) {
        fclose(f);
        return false;
    }
    uint8_t *tag = (uint8_t *)malloc(size);
    if (!tag) { fclose(f); return false; }
    size_t rd = fread(tag, 1, size, f);
    fclose(f);

    bool ok = false;
    uint32_t off = 0;
    if (hdr[5] & 0x40) {  /* 扩展头 */
        if (rd >= 4) {
            uint32_t esz = (ver >= 4) ? id3_syncsafe(tag)
                                      : (((uint32_t)tag[0] << 24) | ((uint32_t)tag[1] << 16) |
                                         ((uint32_t)tag[2] << 8) | tag[3]);
            if (esz > rd) { free(tag); return false; }
            off = (ver >= 4) ? esz : esz + 4;
        }
    }

    while (off + 10 <= rd) {
        if (tag[off] == 0) break;
        char id[5] = { (char)tag[off], (char)tag[off + 1], (char)tag[off + 2], (char)tag[off + 3], 0 };
        if (!isalnum((unsigned char)id[0])) break;
        uint32_t fsz = (ver >= 4) ? id3_syncsafe(tag + off + 4)
                                  : (((uint32_t)tag[off + 4] << 24) | ((uint32_t)tag[off + 5] << 16) |
                                     ((uint32_t)tag[off + 6] << 8) | tag[off + 7]);
        uint32_t fpos = off + 10;
        if (fsz == 0 || fpos + fsz > rd || fpos + fsz < fpos) break;

        if (!strcmp(id, "APIC") && fsz > 10) {
            uint32_t p = fpos + 1;          /* 跳过 encoding */
            uint8_t enc = tag[fpos];
            /* mime：ASCII，0 结尾 */
            while (p < fpos + fsz && tag[p]) p++;
            p++;                             /* 跳过 0 */
            p++;                             /* 跳过 picture type */
            if (enc == 1 || enc == 2) {      /* UTF-16：双字节 0 结尾 */
                while (p + 1 < fpos + fsz && !(tag[p] == 0 && tag[p + 1] == 0)) p += 2;
                p += 2;
            } else {
                while (p < fpos + fsz && tag[p]) p++;
                p++;
            }
            if (p < fpos + fsz && copy_picture(tag + p, fpos + fsz - p)) {
                ok = true;
                break;
            }
        }
        off = fpos + fsz;
    }

    free(tag);
    return ok;
}

/* ---------------------------------------------------------------
 * tjpgd 回调
 * --------------------------------------------------------------- */
typedef struct {
    FILE *file;
    const uint8_t *buf;
    size_t len;
    size_t pos;
    uint16_t w, h;
    lv_color_t *out;
} jctx_t;

static size_t in_func(JDEC *jd, uint8_t *buff, size_t n)
{
    jctx_t *c = (jctx_t *)jd->device;
    if (c->file) {
        if (!buff) return fseek(c->file, (long)n, SEEK_CUR) == 0 ? n : 0;
        return fread(buff, 1, n, c->file);
    }
    size_t avail = (c->pos < c->len) ? (c->len - c->pos) : 0;
    if (n > avail) n = avail;
    if (buff && n) memcpy(buff, c->buf + c->pos, n);
    c->pos += n;
    return n;
}

static int out_func(JDEC *jd, void *bitmap, JRECT *rect)
{
    jctx_t *c = (jctx_t *)jd->device;
    const uint8_t *src = (const uint8_t *)bitmap;
    for (int y = rect->top; y <= rect->bottom; y++) {
        for (int x = rect->left; x <= rect->right; x++) {
            uint8_t r = *src++, g = *src++, b = *src++;
            if ((uint16_t)x < c->w && (uint16_t)y < c->h) {
                c->out[(uint32_t)y * c->w + x] = lv_color_make(r, g, b);
            }
        }
    }
    return 1;
}

static void set_image(unsigned w, unsigned h)
{
    memset(&s_dsc, 0, sizeof(s_dsc));
    s_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
    s_dsc.header.w = w;
    s_dsc.header.h = h;
    s_dsc.data_size = w * h * sizeof(lv_color_t);
    s_dsc.data = (const uint8_t *)s_pixels;
}

static bool decode_png(const uint8_t *data, size_t len)
{
    LodePNGState state;
    lodepng_state_init(&state);
    state.decoder.read_text_chunks = 0;
    state.decoder.max_icc_size = 64 * 1024;
    state.decoder.zlibsettings.max_output_size = (4u << 20) + 16384;
    unsigned w = 0, h = 0;
    unsigned char *rgba = NULL;
    bool ok = lodepng_inspect(&w, &h, &state, data, len) == 0 &&
              w && h && w <= 2047 && h <= 2047 && w * h <= (1u << 20) &&
              lodepng_get_raw_size(w, h, &state.info_png.color) <= (4u << 20) &&
              lodepng_decode(&rgba, &w, &h, &state, data, len) == 0;
    lodepng_state_cleanup(&state);
    if (!ok || !rgba) {
        if (rgba) lv_mem_free(rgba);
        return false;
    }

    unsigned step = 1;
    while (w / (step * 2) >= 196 && h / (step * 2) >= 196) step *= 2;
    unsigned width = w / step, height = h / step;
    s_pixels = (lv_color_t *)heap_caps_malloc(width * height * sizeof(lv_color_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_pixels) {
        const lv_color_t base = lv_color_hex(0x181818);
        for (unsigned y = 0; y < height; y++) {
            for (unsigned x = 0; x < width; x++) {
                const uint8_t *p = rgba + ((y * step) * w + x * step) * 4;
                lv_color_t c = lv_color_make(p[0], p[1], p[2]);
                s_pixels[y * width + x] = p[3] == 255 ? c : lv_color_mix(c, base, p[3]);
            }
        }
        set_image(width, height);
    }
    lv_mem_free(rgba);
    return s_pixels != NULL;
}

static bool decode_jpeg(FILE *file)
{
    size_t pool_sz = 512 + 4096;
    uint8_t *pool = (uint8_t *)malloc(pool_sz);
    if (!pool) return false;

    JDEC jd;
    jctx_t ctx = { file, s_encoded, s_encoded_len, 0, 0, 0, NULL };
    JRESULT res = jd_prepare(&jd, in_func, pool, pool_sz, &ctx);
    if (res != JDR_OK) {
        ESP_LOGW(TAG, "jd_prepare 失败 (%d)", (int)res);
        free(pool);
        return false;
    }

    int scale = 0;
    uint32_t maxdim = jd.width > jd.height ? jd.width : jd.height;
    while (scale < 3 && (maxdim >> (scale + 1)) >= 168) scale++;

    uint32_t w = jd.width >> scale;
    uint32_t h = jd.height >> scale;
    if (w == 0 || h == 0 || w > 2047 || h > 2047 || (uint64_t)w * h * sizeof(lv_color_t) > (2u << 20)) {
        free(pool);
        return false;
    }

    s_pixels = (lv_color_t *)heap_caps_malloc((size_t)w * h * sizeof(lv_color_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_pixels) s_pixels = (lv_color_t *)malloc((size_t)w * h * sizeof(lv_color_t));
    if (!s_pixels) { free(pool); return false; }

    ctx.w = (uint16_t)w;
    ctx.h = (uint16_t)h;
    ctx.out = s_pixels;

    res = jd_decomp(&jd, out_func, (uint8_t)scale);
    free(pool);
    if (res != JDR_OK) {
        ESP_LOGW(TAG, "jd_decomp 失败 (%d)", (int)res);
        heap_caps_free(s_pixels);
        s_pixels = NULL;
        return false;
    }

    set_image(w, h);
    ESP_LOGI(TAG, "封面解码成功 %dx%d -> %ux%u", jd.width, jd.height, (unsigned)w, (unsigned)h);
    return true;
}

static bool decode_file(FILE *file)
{
    uint8_t head[8];
    if (fread(head, 1, sizeof(head), file) != sizeof(head)) return false;
    if (head[0] == 0xff && head[1] == 0xd8) return fseek(file, 0, SEEK_SET) == 0 && decode_jpeg(file);
    if (!is_png(head, sizeof(head)) || fseek(file, 0, SEEK_END) != 0) return false;
    long length = ftell(file);
    if (length < 33 || length > (2L << 20) || fseek(file, 0, SEEK_SET) != 0) return false;
    size_t size = (size_t)length;
    auto *data = (uint8_t *)heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) return false;
    bool ok = fread(data, 1, size, file) == size && decode_png(data, size);
    heap_caps_free(data);
    return ok;
}

static bool load_directory_cover(const char *track)
{
    const char *slash = strrchr(track, '/');
    const char *filename = slash ? slash + 1 : track;
    const char *dot = strrchr(filename, '.');
    size_t prefix = filename - track;
    if (prefix >= sizeof(s_path)) return false;
    char path[sizeof(s_path) + sizeof("albumart.jpeg")];
    memcpy(path, track, prefix);
    static const char *const common[] = {"cover", "folder", "albumart", "album", "front"};
    static const char *const extensions[] = {".jpg", ".png", ".jpeg"};
    auto try_stem = [&](const char *stem, size_t length) {
        if (!length || prefix + length + sizeof(".jpeg") > sizeof(path)) return false;
        memcpy(path + prefix, stem, length);
        for (const char *ext : extensions) {
            memcpy(path + prefix + length, ext, strlen(ext) + 1);
            FILE *file = fopen(path, "rb");
            if (!file) continue;
            bool ok = decode_file(file);
            fclose(file);
            if (ok) {
                ESP_LOGI(TAG, "目录封面: %s", path);
                return true;
            }
        }
        return false;
    };
    if (dot && try_stem(filename, dot - filename)) return true;
    for (const char *name : common) {
        if (try_stem(name, strlen(name))) return true;
    }
    return false;
}

bool album_art_get(const char *path, lv_img_dsc_t *out_dsc)
{
    if (!path || !*path || !out_dsc) return false;
    if (s_valid && strcmp(path, s_path) == 0) {
        *out_dsc = s_dsc;
        return true;
    }
    album_art_release();
    bool decoded = false;
    if (extract_flac(path) || extract_id3(path)) {
        decoded = is_png(s_encoded, s_encoded_len) ? decode_png(s_encoded, s_encoded_len) : decode_jpeg(NULL);
    }
    free_encoded();
    if (!decoded && !load_directory_cover(path)) return false;
    snprintf(s_path, sizeof(s_path), "%s", path);
    s_valid = true;
    *out_dsc = s_dsc;
    return true;
}
