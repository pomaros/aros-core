/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 *
 * Licensed under the AROS Public License (APL) Version 1.1
 *
 * Desc: The screen of a boot that stopped: how far it came, why, on what,
 *       the last log lines, and a QR code that opens a prefilled report.
 *       Freestanding; the loader and the kernel share it.
 */

#ifndef AROS_APPLE_BOOT_DIAG_H
#define AROS_APPLE_BOOT_DIAG_H

#include <stdint.h>

#define BOOT_DIAG_LINES 8U
#define BOOT_DIAG_LINE 92U

/* The repository whose "new issue" page the QR code opens. */
#ifndef BOOT_DIAG_REPOSITORY
#define BOOT_DIAG_REPOSITORY "pomaros/aros-core"
#endif

struct BootDiagPanel {
    volatile uint32_t *pixels;      /* 32-bit pixels */
    uint64_t pitch;                 /* bytes a row */
    uint32_t width;
    uint32_t height;
    int ten_bit;                    /* X2R10G10B10, otherwise 8 bits a channel */
};

/*
 * Everything here ends up in the QR code, which is photographed and posted:
 * no serial number, no address, no name of a person or a network. The caller
 * chooses the log lines with that in mind.
 */
struct BootDiagReport {
    const char *stopped;            /* one line: what happened */
    const char *model;              /* or NULL */
    uint32_t stage;                 /* the last stage reached (boot_stage_row.h) */
    uint64_t code;
    uint64_t generation;            /* 0: unknown */
    uint32_t build;                 /* first four bytes of the bundle's SHA-256, 0: unknown */
    uint32_t lines;
    char line[BOOT_DIAG_LINES][BOOT_DIAG_LINE];
};

/* Draws the screen. Returns the QR code's size in modules, 0 without one. Not reentrant. */
int BootDiagDraw(const struct BootDiagPanel *panel, const struct BootDiagReport *report);

/*
 * Moves the screen BootDiagDraw left: the apple falls during the first second,
 * then the frame blinks. A caller that cannot come back leaves a finished screen.
 */
void BootDiagStep(const struct BootDiagPanel *panel, uint32_t elapsed_ms);

/* Writes the URL the QR code carries, for the tests. Returns its length. */
uint32_t BootDiagUrl(const struct BootDiagReport *report, char *out, uint32_t capacity);

#endif /* AROS_APPLE_BOOT_DIAG_H */
