/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 *
 * Licensed under the AROS Public License (APL) Version 1.1
 *
 * Desc: The screen of a boot that stopped, see boot_diag.h. It takes no
 *       lock, allocates nothing and calls nothing outside this file but the
 *       compiler's memory functions. The QR code comes from Nayuki's
 *       qrcodegen (MIT), compiled into this file unmodified.
 */

#ifndef NDEBUG
#define NDEBUG
#endif
#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "boot_diag.h"
#include "boot_font.h"
#include "boot_stage_row.h"

/* What qrcodegen takes from the C library beyond the memory functions. The
 * library is not there when this runs, so the names must not reach it. */
static inline size_t diag_strlen(const char *text)
{
    size_t length = 0;

    while (((const volatile char *)text)[length] != 0)
        ++length;
    return length;
}

static inline char *diag_strchr(const char *text, int chr)
{
    for (;; ++text) {
        if (*text == (char)chr)
            return (char *)(uintptr_t)text;
        if (*text == 0)
            return NULL;
    }
}

#undef strlen
#undef strchr
#undef abs
#undef labs
#define strlen(text) diag_strlen(text)
#define strchr(text, chr) diag_strchr(text, chr)
#define abs(value) __builtin_abs(value)
#define labs(value) __builtin_labs(value)
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunused-parameter"
#endif
#include "qrcodegen.c"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#define QR_MAX_VERSION 25               /* 1273 bytes at the low correction level */
#define URL_CAPACITY 1200U

static uint8_t qr_code[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)];
static uint8_t qr_work[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)];
static char url[URL_CAPACITY];

struct writer {
    char *out;
    uint32_t length;
    uint32_t capacity;
    int encode;                         /* percent-encode for a query value */
};

static void put_raw_chr(struct writer *w, char chr)
{
    if (w->length + 1U < w->capacity)
        w->out[w->length++] = chr;
}

static void put_chr(struct writer *w, char chr)
{
    static const char hex[] = "0123456789ABCDEF";
    uint8_t c = (uint8_t)chr;

    if (!w->encode || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') || c == '-' || c == '.' || c == '_') {
        put_raw_chr(w, chr);
    } else if (c == ' ') {
        put_raw_chr(w, '+');
    } else if (w->length + 4U < w->capacity) {  /* never half an escape */
        put_raw_chr(w, '%');
        put_raw_chr(w, hex[c >> 4]);
        put_raw_chr(w, hex[c & 15U]);
    }
}

static void put_text(struct writer *w, const char *text)
{
    while (*text != 0)
        put_chr(w, *text++);
}

static void put_decimal(struct writer *w, uint64_t value, uint32_t digits)
{
    char text[20];
    uint32_t count = 0;

    do {
        text[count++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value != 0);
    while (digits > count) {
        put_chr(w, '0');
        --digits;
    }
    while (count != 0)
        put_chr(w, text[--count]);
}

static void put_hex(struct writer *w, uint64_t value, uint32_t digits)
{
    static const char hex[] = "0123456789abcdef";

    while (digits < 16U && (value >> (4U * digits)) != 0)
        ++digits;
    while (digits != 0)
        put_chr(w, hex[(value >> (4U * --digits)) & 15U]);
}

static const char *stage_name(uint32_t stage)
{
    static const char *const names[STAGE_CELLS + 1U] = {
        "power on", "firmware", "U-Boot", "loader", "kernel image", "memory map",
        "Exec", "memory", "modules", "devices", "DOS", "Startup-Sequence", "desktop"
    };

    return names[boot_stage_cell(stage)];
}

enum { ROW_STAGE, ROW_CODE, ROW_SYSTEM, ROW_MODEL, ROW_COUNT };

static void put_row(struct writer *w, const struct BootDiagReport *report, uint32_t row)
{
    switch (row) {
    case ROW_STAGE:
        put_text(w, "Stage: ");
        put_decimal(w, report->stage, 2);
        put_text(w, " ");
        put_text(w, stage_name(report->stage));
        break;
    case ROW_CODE:
        put_text(w, "Code: ");
        put_hex(w, report->code, 8);
        break;
    case ROW_SYSTEM:
        put_text(w, "System: ");
        if (report->generation != 0) {
            put_text(w, "sequence ");
            put_decimal(w, report->generation, 1);
        } else
            put_text(w, "not loaded");
        if (report->build != 0) {
            put_text(w, " build ");
            put_hex(w, report->build, 8);
        }
        break;
    default:
        put_text(w, "Machine: ");
        put_text(w, report->model != NULL ? report->model : "Apple silicon");
        break;
    }
}

uint32_t BootDiagUrl(const struct BootDiagReport *report, char *out, uint32_t capacity)
{
    struct writer w = { out, 0, capacity, 0 };
    uint32_t row;

    if (capacity == 0)
        return 0;
    put_text(&w, "https://github.com/" BOOT_DIAG_REPOSITORY "/issues/new?title=");
    w.encode = 1;
    put_text(&w, "Boot stopped at stage ");
    put_decimal(&w, report->stage, 2);
    put_text(&w, ", code ");
    put_hex(&w, report->code, 8);
    w.encode = 0;
    put_text(&w, "&body=");
    w.encode = 1;
    put_text(&w, report->stopped);
    for (row = 0; row < ROW_COUNT; ++row) {
        put_chr(&w, '\n');
        put_row(&w, report, row);
    }
    /* The newest lines matter most: when they do not all fit, the oldest go. */
    if (report->lines != 0) {
        uint32_t first = report->lines;
        uint32_t room = capacity - w.length > 40U ? capacity - w.length - 40U : 0;

        while (first != 0) {
            const char *text = report->line[first - 1U];
            uint32_t cost = 3U;

            for (; *text != 0; ++text)
                cost += (*text >= '0' && *text <= '9') || (*text >= 'A' && *text <= 'Z') ||
                    (*text >= 'a' && *text <= 'z') || *text == '-' || *text == '.' ||
                    *text == '_' || *text == ' ' ? 1U : 3U;
            if (cost > room)
                break;
            room -= cost;
            --first;
        }
        if (first < report->lines)
            put_text(&w, "\n\nLog:");
        for (; first < report->lines; ++first) {
            put_chr(&w, '\n');
            put_text(&w, report->line[first]);
        }
    }
    out[w.length] = 0;
    return w.length;
}

static uint32_t colour(const struct BootDiagPanel *panel, uint32_t rgb)
{
    uint32_t r = (rgb >> 16) & 255U, g = (rgb >> 8) & 255U, b = rgb & 255U;

    return panel->ten_bit ? (r << 22) | (g << 12) | (b << 2) : rgb;
}

static void box(const struct BootDiagPanel *panel, uint32_t x, uint32_t y,
    uint32_t w, uint32_t h, uint32_t value)
{
    uint32_t row, column;

    if (x >= panel->width || y >= panel->height)
        return;
    if (w > panel->width - x)
        w = panel->width - x;
    if (h > panel->height - y)
        h = panel->height - y;
    for (row = 0; row < h; ++row) {
        volatile uint32_t *line = (volatile uint32_t *)((uintptr_t)panel->pixels +
            (uint64_t)(y + row) * panel->pitch) + x;

        for (column = 0; column < w; ++column)
            line[column] = value;
    }
}

/* Text cut at the right limit. Returns the y of the next line. */
static uint32_t text_at(const struct BootDiagPanel *panel, uint32_t x, uint32_t y,
    uint32_t limit, uint32_t scale, uint32_t value, const char *text)
{
    uint32_t gx, gy;

    for (; *text != 0 && x + GLYPH_W * scale <= limit; ++text, x += (GLYPH_W + 1U) * scale) {
        uint8_t c = (uint8_t)*text;
        const uint8_t *bits = font[(c >= 0x20 && c <= 0x7e ? c : '?') - 0x20];

        for (gy = 0; gy < GLYPH_H; ++gy)
            for (gx = 0; gx < GLYPH_W; ++gx)
                if ((bits[gy] >> (GLYPH_W - 1U - gx)) & 1U)
                    box(panel, x + gx * scale, y + gy * scale, scale, scale, value);
    }
    return y + (GLYPH_H + 4U) * scale;
}

/* The screen's measures: the shorter side decides, so that a small panel still shows it all. */
struct layout {
    uint32_t scale, margin, frame;
    uint32_t inner;                     /* height inside the Guru's frame */
};

static int measure(const struct BootDiagPanel *panel, struct layout *l)
{
    if (panel->pixels == NULL || panel->pitch < (uint64_t)panel->width * 4U ||
            panel->width < 640U || panel->height < 400U)
        return 0;
    l->scale = panel->height / 400U < panel->width / 640U ?
        panel->height / 400U : panel->width / 640U;
    l->margin = 16U * l->scale;
    l->frame = 3U * l->scale;
    l->inner = 52U * l->scale;
    return 1;
}

/* An apple that has fallen and now thinks about it: eyes closed, one leaf. */
#define APPLE_W 18U
#define APPLE_H 17U
static const char apple[APPLE_H][APPLE_W + 1U] = {
    ".........W.LLL....",
    ".........WLLLL....",
    ".........WLL......",
    "...AAAA..W.AAAA...",
    "..AAAAAAAAAAAAAA..",
    ".AHHAAAAAAAAAAAAA.",
    ".AHAAAAAAAAAAAAAD.",
    "AAHAAAAAAAAAAAAADD",
    "AAAAAAAAAAAAAAAADD",
    "AAAKAAKAAAAKAAKADD",
    "AAAAKKAAAAAAKKAADD",
    "AAAAAAAAAAAAAAAADD",
    ".AAAAAAKAAKAAAADD.",
    ".AAAAAAAKKAAAAADD.",
    "..AAAAAAAAAAAADD..",
    "...AAAAAAAAADDD...",
    "....DDDD..DDDD....",
};

#define APPLE_FLOOR 3U                  /* dots between the apple and the frame */

/* The apple, up units of the scale above its resting place: it falls from the top of the
 * panel, in front of the frame, and what it uncovers is drawn again. */
static void apple_at(const struct BootDiagPanel *panel, const struct layout *l, uint32_t up)
{
    const uint32_t dot = 2U * l->scale;
    const uint32_t x = panel->width - l->margin - l->frame - (APPLE_W + 4U) * dot;
    const uint32_t top = l->margin + l->frame;
    const uint32_t y = top + l->inner - (APPLE_H + APPLE_FLOOR) * dot - up * l->scale;
    const uint32_t end = y + APPLE_H * dot;
    uint32_t row, column;

    box(panel, x, 0, APPLE_W * dot, y, 0);
    if (y > l->margin)
        box(panel, x, l->margin, APPLE_W * dot, y < top ? y - l->margin : l->frame,
            colour(panel, 0xffb547U));
    for (row = 0; row < APPLE_H; ++row)
        for (column = 0; column < APPLE_W; ++column) {
            char c = apple[row][column];
            uint32_t rgb = c == 'A' ? 0xffb547U : c == 'D' ? 0xc97f1cU : c == 'H' ? 0xffe2b0U :
                c == 'L' ? 0x7aa5ffU : c == 'W' ? 0xf0f0f0U : 0;

            box(panel, x + column * dot, y + row * dot, dot, dot, colour(panel, rgb));
        }
    box(panel, x, end, APPLE_W * dot, top + l->inner - end, 0);
}

static void frame_in(const struct BootDiagPanel *panel, const struct layout *l, uint32_t value)
{
    const uint32_t width = panel->width - 2U * l->margin, height = l->inner + 2U * l->frame;

    box(panel, l->margin, l->margin, width, l->frame, value);
    box(panel, l->margin, l->margin + height - l->frame, width, l->frame, value);
    box(panel, l->margin, l->margin, l->frame, height, value);
    box(panel, l->margin + width - l->frame, l->margin, l->frame, height, value);
}

/* The apple falls, bounces once, and the frame blinks while it thinks. */
void BootDiagStep(const struct BootDiagPanel *panel, uint32_t elapsed_ms)
{
    enum { FALL = 450, BOUNCE = 350, REST = 1000, BLINK = 750, HEIGHT = 31, HOP = 8 };
    static uint32_t drawn = ~0U;
    uint32_t t = elapsed_ms, up = 0, lit = 1, state;
    struct layout l;

    if (!measure(panel, &l))
        return;
    if (t < FALL)
        up = HEIGHT * (FALL * FALL - t * t) / (FALL * FALL);
    else if (t < FALL + BOUNCE) {
        t -= FALL;
        up = HOP * 4U * t * (BOUNCE - t) / (BOUNCE * BOUNCE);
    } else if (t >= REST)
        lit = ((t - REST) / BLINK) & 1U;
    state = up * 2U + lit;
    if (state == drawn)
        return;
    if (drawn == ~0U || drawn / 2U != up)
        apple_at(panel, &l, up);
    if (drawn == ~0U || ((drawn ^ state) & 1U))
        frame_in(panel, &l, lit ? colour(panel, 0xffb547U) : 0);
    drawn = state;
}

int BootDiagDraw(const struct BootDiagPanel *panel, const struct BootDiagReport *report)
{
    const uint32_t amber = colour(panel, 0xffb547U), blue = colour(panel, 0x7aa5ffU);
    const uint32_t white = colour(panel, 0xf0f0f0U), black = 0;
    struct layout l;
    uint32_t scale, margin, left, right, y, row, module, qr_x, qr_y, side;
    char text[BOOT_DIAG_LINE];
    int size = 0, qx, qy;

    if (!measure(panel, &l))
        return 0;
    scale = l.scale;
    margin = l.margin;

    if (BootDiagUrl(report, url, sizeof(url)) != 0 &&
            qrcodegen_encodeText(url, qr_work, qr_code, qrcodegen_Ecc_LOW,
                qrcodegen_VERSION_MIN, QR_MAX_VERSION, qrcodegen_Mask_AUTO, 0))
        size = qrcodegen_getSize(qr_code);

    box(panel, 0, 0, panel->width, panel->height, black);

    /* The Guru's frame, in the logo's amber, with the last stage and the code as its number. */
    frame_in(panel, &l, amber);
    {
        struct writer w = { text, 0, sizeof(text), 0 };

        put_text(&w, "Newton Meditation #");
        put_decimal(&w, report->stage, 8);
        put_chr(&w, '.');
        put_hex(&w, report->code, 8);
        text[w.length] = 0;
    }
    y = text_at(panel, margin + 4U * l.frame, margin + l.frame + 10U * scale,
        panel->width - margin - 48U * scale, 2U * scale, amber, text);
    (void)text_at(panel, margin + 4U * l.frame, y - 4U * scale, panel->width - margin - 48U * scale,
        scale, white, "An apple has fallen. Think about it.");
    apple_at(panel, &l, 0);
    y = 2U * margin + 2U * l.frame + l.inner;

    /* The QR code: whole pixels a module, its quiet zone of four modules white. */
    right = panel->width - margin;
    if (size != 0) {
        uint32_t room = panel->height - margin - y;

        if (room > panel->width / 2U - margin)
            room = panel->width / 2U - margin;
        module = room / ((uint32_t)size + 8U);
        if (module >= 2U) {
            side = module * ((uint32_t)size + 8U);
            qr_x = panel->width - margin - side;
            qr_y = y;
            box(panel, qr_x, qr_y, side, side, white);
            for (qy = 0; qy < size; ++qy)
                for (qx = 0; qx < size; ++qx)
                    if (qrcodegen_getModule(qr_code, qx, qy))
                        box(panel, qr_x + ((uint32_t)qx + 4U) * module,
                            qr_y + ((uint32_t)qy + 4U) * module, module, module, black);
            right = qr_x - margin;
        } else
            size = 0;
    }

    left = margin;
    y = text_at(panel, left, y, right, scale, white, "PomAROS could not start.");
    y = text_at(panel, left, y, right, scale, white, report->stopped);
    y += 4U * scale;
    for (row = 0; row < ROW_COUNT; ++row) {
        struct writer w = { text, 0, sizeof(text), 0 };

        put_row(&w, report, row);
        text[w.length] = 0;
        y = text_at(panel, left, y, right, scale, blue, text);
    }
    y += 4U * scale;
    for (row = 0; row < report->lines; ++row) {
        /* A long line continues below: the end of a log line is often its point. */
        uint32_t fit = (right - left) / ((GLYPH_W + 1U) * scale);
        const char *rest = report->line[row];
        uint32_t length = (uint32_t)diag_strlen(rest);

        for (;;) {
            y = text_at(panel, left, y, right, scale, white, rest) - 2U * scale;
            if (fit == 0 || length <= fit)
                break;
            rest += fit;
            length -= fit;
        }
    }
    y += 6U * scale;
    if (size != 0)
        y = text_at(panel, left, y, right, scale, amber, "Scan the code to report this.");
    (void)text_at(panel, left, y, right, scale, amber, "Hold the power button to turn off.");
    return size;
}
