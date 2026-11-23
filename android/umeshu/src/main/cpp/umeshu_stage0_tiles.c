#include "umeshu_stage0_tiles.h"

#include <stddef.h>
#include <string.h>

struct rect { int64_t x0, y0, x1, y1; };
struct canvas { uint32_t *pixels; uint32_t stride; struct rect clip; };

static int64_t smaller(int64_t a, int64_t b) { return a < b ? a : b; }
static int64_t larger(int64_t a, int64_t b) { return a > b ? a : b; }

static struct rect intersect(struct rect a, struct rect b) {
    return (struct rect){larger(a.x0, b.x0), larger(a.y0, b.y0),
                         smaller(a.x1, b.x1), smaller(a.y1, b.y1)};
}

static uint32_t rgba(uint8_t r, uint8_t g, uint8_t b) {
    const uint8_t bytes[4] = {r, g, b, 255};
    uint32_t pixel;
    memcpy(&pixel, bytes, sizeof(pixel));
    return pixel;
}

static void fill(struct canvas c, struct rect rect, uint32_t color) {
    rect = intersect(rect, c.clip);
    if (rect.x0 >= rect.x1 || rect.y0 >= rect.y1) return;
    for (int64_t y = rect.y0; y < rect.y1; ++y) {
        uint32_t *row = c.pixels + (size_t)y * c.stride;
        for (int64_t x = rect.x0; x < rect.x1; ++x) row[x] = color;
    }
}

static const struct { char ch; uint8_t rows[7]; } font[] = {
    {'0',{14,17,19,21,25,17,14}}, {'1',{4,12,4,4,4,4,14}},
    {'2',{14,17,1,2,4,8,31}},     {'3',{30,1,1,14,1,1,30}},
    {'4',{2,6,10,18,31,2,2}},     {'5',{31,16,16,30,1,1,30}},
    {'6',{14,16,16,30,17,17,14}}, {'7',{31,1,2,4,8,8,8}},
    {'8',{14,17,17,14,17,17,14}}, {'9',{14,17,17,15,1,1,14}},
    {'C',{14,17,16,16,16,17,14}}, {'D',{30,17,17,17,17,17,30}},
    {'E',{31,16,16,30,16,16,31}}, {'F',{31,16,16,30,16,16,16}},
    {'G',{14,17,16,23,17,17,14}}, {'I',{14,4,4,4,4,4,14}},
    {'K',{17,18,20,24,20,18,17}}, {'L',{16,16,16,16,16,16,31}},
    {'M',{17,27,21,21,17,17,17}}, {'N',{17,25,25,21,19,19,17}},
    {'P',{30,17,17,30,16,16,16}}, {'R',{30,17,17,30,20,18,17}},
    {'T',{31,4,4,4,4,4,4}},       {'U',{17,17,17,17,17,17,14}},
    {'V',{17,17,17,17,17,10,4}},  {':',{0,4,4,0,4,4,0}},
    {'-',{0,0,0,31,0,0,0}}
};

static void text(struct canvas c, int64_t x, int64_t y, const char *s,
                 int64_t scale, uint32_t color) {
    for (; *s; ++s, x += 6 * scale) {
        size_t i = 0;
        while (i < sizeof(font) / sizeof(font[0]) && font[i].ch != *s) ++i;
        if (i == sizeof(font) / sizeof(font[0])) continue;
        for (int row = 0; row < 7; ++row) {
            for (int col = 0; col < 5; ++col) {
                if (!(font[i].rows[row] & (16 >> col))) continue;
                int64_t left = x + col * scale, top = y + row * scale;
                fill(c, (struct rect){left, top, left + scale, top + scale}, color);
            }
        }
    }
}

/* All callers reserve space for twenty decimal digits plus a terminator. */
static void decimal(char *out, uint64_t n) {
    char reversed[20];
    size_t count = 0;
    do {
        reversed[count++] = (char)('0' + n % 10);
        n /= 10;
    } while (n);
    while (count) *out++ = reversed[--count];
    *out = '\0';
}

static int64_t header(struct canvas c, uint32_t w, uint32_t h,
                      const struct umeshu_stage0_frame *f) {
    char pid[25] = "PID:", gen[25] = "GEN:", frm[25] = "FRM:", tile[27] = "TILE:";
    decimal(pid + 4, f->pid);
    decimal(gen + 4, f->generation);
    decimal(frm + 4, f->frame_number);
    if (f->active_tile < 0) tile[5] = '-';
    decimal(tile + strlen(tile), f->active_tile < 0 ? (uint64_t)-(int64_t)f->active_tile
                                                    : (uint64_t)f->active_tile);
    const char *words[] = {f->producer_tag ? f->producer_tag : "CPU", pid, gen, frm, tile};
    size_t count = sizeof(words) / sizeof(words[0]);
    int64_t units = 0;
    for (size_t i = 0; i < count; ++i) units += 6 * (int64_t)(strlen(words[i]) + 1);
    int64_t scale = larger(1, smaller(w / units, h / 90));
    int64_t x = scale, y = scale, xs[5], ys[5];
    for (size_t i = 0; i < count; ++i) {
        int64_t word_width = (int64_t)strlen(words[i]) * 6 * scale;
        if (i && x + word_width > w) { x = scale; y += 8 * scale; }
        xs[i] = x;
        ys[i] = y;
        x += word_width + 6 * scale;
    }
    int64_t bottom = smaller(y + 8 * scale, ((int64_t)h + 3) / 4);
    c.clip = intersect(c.clip, (struct rect){0, 0, w, bottom});
    fill(c, c.clip, rgba(18, 25, 38));
    for (size_t i = 0; i < count; ++i) text(c, xs[i], ys[i], words[i], scale, UINT32_MAX);
    return bottom;
}

int32_t umeshu_stage0_tile_at(int32_t cx, int32_t cy, uint32_t width, uint32_t height) {
    if (!width || !height) return -1;
    int64_t x = smaller(larger(cx, 0), width - 1);
    int64_t y = smaller(larger(cy, 0), height - 1);
    return (int32_t)((4 * y / height) * 4 + 4 * x / width);
}

void umeshu_stage0_render_tiles(uint32_t *pixels, uint32_t stride_pixels,
                               uint32_t width, uint32_t height,
                               const struct umeshu_stage0_frame *frame,
                               const int32_t clip[4]) {
    static const uint8_t colors[16][3] = {
        {133,54,66}, {152,75,45}, {134,101,40}, {82,112,42},
        {36,113,73}, {27,114,109}, {29,100,135}, {48,78,150},
        {82,63,144}, {117,59,137}, {143,54,105}, {106,69,55},
        {78,90,112}, {75,106,85}, {111,86,109}, {60,95,109}
    };
    if (!pixels || !frame || !width || !height || stride_pixels < width ||
        (uint64_t)(height - 1) * stride_pixels + width > SIZE_MAX / sizeof(*pixels)) return;
    struct canvas c = {pixels, stride_pixels, {0, 0, width, height}};
    if (clip) c.clip = intersect(c.clip, (struct rect){clip[0], clip[1], clip[2], clip[3]});
    if (c.clip.x0 >= c.clip.x1 || c.clip.y0 >= c.clip.y1) return;
    if (frame->content_width && frame->content_height) {
        uint32_t vw = width, vh = height;
        if ((uint64_t)width * frame->content_height > (uint64_t)height * frame->content_width)
            vw = (uint32_t)larger(1, ((uint64_t)height * frame->content_width + frame->content_height / 2) / frame->content_height);
        else
            vh = (uint32_t)larger(1, ((uint64_t)width * frame->content_height + frame->content_width / 2) / frame->content_width);
        if (vw != width || vh != height) {
            int64_t x = (width - vw) / 2, y = (height - vh) / 2;
            const uint32_t black = rgba(0, 0, 0);
            fill(c, (struct rect){0, 0, width, y}, black);
            fill(c, (struct rect){0, y + vh, width, height}, black);
            fill(c, (struct rect){0, y, x, y + vh}, black);
            fill(c, (struct rect){x + vw, y, width, y + vh}, black);
            c.clip = intersect(c.clip, (struct rect){x, y, x + vw, y + vh});
            if (c.clip.x0 >= c.clip.x1 || c.clip.y0 >= c.clip.y1) return;
            c.clip.x0 -= x; c.clip.x1 -= x;
            c.clip.y0 -= y; c.clip.y1 -= y;
            c.pixels += (size_t)y * c.stride + (size_t)x;
            width = vw;
            height = vh;
        }
    }
    int64_t header_bottom = header(c, width, height, frame);
    for (int i = 0; i < 16; ++i) {
        /* ceil(i * size / 4) inverts tile_at's floor(4 * coordinate / size). */
        int64_t left = ((i % 4) * (int64_t)width + 3) / 4;
        int64_t right = ((i % 4 + 1) * (int64_t)width + 3) / 4;
        int64_t top = larger(((i / 4) * (int64_t)height + 3) / 4, header_bottom);
        int64_t bottom = ((i / 4 + 1) * (int64_t)height + 3) / 4;
        struct canvas cell = c;
        cell.clip = intersect(c.clip, (struct rect){left, top, right, bottom});
        if (cell.clip.x0 >= cell.clip.x1 || cell.clip.y0 >= cell.clip.y1) continue;
        int64_t w = right - left, h = bottom - top;
        int active = (i == frame->active_tile);
        int64_t border = active ? larger(2, smaller(w, h) / 30) : 1;
        const uint32_t dark = rgba(18, 25, 38);
        fill(cell, cell.clip, active ? UINT32_MAX : dark);
        fill(cell, (struct rect){left + border, top + border, right - border, bottom - border},
             rgba(colors[i][0], colors[i][1], colors[i][2]));
        char label[3] = {0};
        if (i < 10) label[0] = (char)('0' + i);
        else { label[0] = '1'; label[1] = (char)('0' + i - 10); }
        int64_t units = (int64_t)strlen(label) * 6 - 1;
        int64_t scale = larger(1, smaller(w / (units + 6), h / 12));
        int64_t x = left + (w - units * scale) / 2, y = top + (h - 7 * scale) / 2;
        if (active) fill(cell, (struct rect){x - scale, y - scale, x + (units + 1) * scale,
                                            y + 8 * scale}, UINT32_MAX);
        text(cell, x, y, label, scale, active ? dark : UINT32_MAX);
    }
}
