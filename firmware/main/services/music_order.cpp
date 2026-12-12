#include "music_order.h"
#include <stdint.h>
#include <string.h>

static const uint16_t pinyin_rank[] = {
#include "pinyin_order.inc"
};
static_assert(sizeof(pinyin_rank) / sizeof(*pinyin_rank) == 0xa000 - 0x3400, "Incomplete pinyin table");

static unsigned lower_ascii(unsigned c)
{
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

bool music_playable(const char *name)
{
    if (name[0] == '.') return false;
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    char ext[5];
    size_t n = strlen(dot + 1);
    if (n >= sizeof(ext)) return false;
    for (size_t i = 0; i <= n; ++i) ext[i] = (char)lower_ascii((unsigned char)dot[i + 1]);
    return !strcmp(ext, "wav") || !strcmp(ext, "flac") || !strcmp(ext, "mp3") ||
           !strcmp(ext, "aac") || !strcmp(ext, "m4a") || !strcmp(ext, "dsf") || !strcmp(ext, "dsd");
}

// Consume one UTF-8 scalar. Invalid or truncated input still makes progress.
static unsigned next_char(const char *&s)
{
    unsigned c = (unsigned char)*s;
    if (!c) return 0;
    ++s;
    if (c < 0x80) return lower_ascii(c);
    if (c < 0xc2 || c > 0xf4) return 0xfffd;
    int more = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
    c &= 0x7f >> (more + 1);
    while (more--) {
        if ((*s & 0xc0) != 0x80) return 0xfffd;
        c = (c << 6) | (*s++ & 0x3f);
    }
    if (c >= 0xff01 && c <= 0xff5e) c -= 0xfee0;  // 全角英数及标点
    return lower_ascii(c);
}

static bool digit(unsigned c) { return c >= '0' && c <= '9'; }

static unsigned weight(unsigned c, bool first)
{
    if (!c) return 0;
    // 内部的分隔符排在字母前，让 A.flac 在 AA.flac 之前。
    if (!first && (c == '.' || c == ' ' || c == '-' || c == '_')) return c;
    if (digit(c)) return 0x100 + c;
    if (c >= 'a' && c <= 'z') return 0x200 + c;
    if (c >= 0x3400 && c <= 0x9fff) return 0x300 + pinyin_rank[c - 0x3400];
    return 0x10000 + c;
}

int music_compare_names(const char *a, const char *b)
{
    const char *left = a, *right = b;
    int padding = 0;
    bool first = true;
    unsigned x = next_char(left), y = next_char(right);
    while (x && y) {
        if (digit(x) && digit(y)) {
            // 按有效位数和首个不同的数字比较，避免长编号转整数溢出。
            int zeros = 0;
            while (x == '0') { ++zeros; x = next_char(left); }
            while (y == '0') { --zeros; y = next_char(right); }
            if (!padding) padding = zeros;
            int diff = 0;
            while (digit(x) && digit(y)) {
                if (!diff) diff = (int)x - (int)y;
                x = next_char(left);
                y = next_char(right);
            }
            if (digit(x) != digit(y)) return digit(x) ? 1 : -1;
            if (diff) return diff;
        } else {
            if (x != y) return (int)weight(x, first) - (int)weight(y, first);
            x = next_char(left);
            y = next_char(right);
        }
        first = false;
    }
    if (x || y) return x ? 1 : -1;
    // 相同读序时优先零填充较少的名称，最后按原始字节打破平局，保证翻页边界唯一。
    return padding ? padding : strcmp(a, b);
}
