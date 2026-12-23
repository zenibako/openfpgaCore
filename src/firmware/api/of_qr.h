//------------------------------------------------------------------------------
// SPDX-License-Identifier: Apache-2.0
// SPDX-FileType: SOURCE
//------------------------------------------------------------------------------

/*
 * of_qr.h -- text as a QR code on screen.
 *
 * Lets a log or benchmark report leave the Pocket as a phone photo instead
 * of through the SD card. The code holds
 *
 *     "PQ1:"      + base45 (RFC 9285) of a zlib stream of the text   (one code)
 *     "PQ1 i/N:"  + the same, for page i of N                          (paged)
 *
 * all in the QR alphanumeric set, error correction low (raised when there is
 * room). To read it back: strip the prefix, base45-decode, zlib-decompress,
 * and join pages 1..N in order. The zlib checksum makes a bad read fail
 * loudly. The pocket-dev-tools PQ1 decoder does this from photos or text.
 *
 * Header-only, so ports that stage only the SDK's headers get it: define
 * OF_QR_IMPLEMENTATION in exactly one C file before including this header.
 * That also compiles the vendored qrcodegen (qrcodegen/, MIT) and the SDK's
 * zlib writer (of_deflate.h).
 *
 * Making a code takes up to a few hundred ms on the Pocket (it compresses
 * the text, and when the text is too long, compresses it again while it
 * looks for the most that fits): make it once per screen, then draw it.
 */

#ifndef OF_QR_H
#define OF_QR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "qrcodegen/qrcodegen.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t code[qrcodegen_BUFFER_LEN_MAX]; /* the symbol, in qrcodegen's format */
    int size;                               /* modules per side; 0 if nothing was made */
    int scale;                              /* screen pixels per module */
    int border;                             /* light modules around the code */
    size_t used;                            /* bytes of the text the code holds */
    size_t total;                           /* bytes of the text offered */
    int page, pages;                        /* 1-based page of a paged text; 1 of 1 otherwise */
} of_qr_t;

/* Most pages of_qr_paginate makes. */
#define OF_QR_MAX_PAGES 16

/* One code for the whole text: the largest that fits a width x height
 * screen at 3 pixels per module, else 2, always with a four-module quiet
 * zone. If the text does not fit, the code holds as much as does from its
 * start (or, with keep_end, from its end) on whole lines, and says so in a
 * last line. header, if not NULL, goes in front and is always kept.
 * Returns false if nothing fits or memory ran out. */
bool of_qr_make(of_qr_t *qr, const char *header, const char *text, size_t len, bool keep_end, int width,
                int height);

/* Splits text into pages that each fit one code on a width x height screen,
 * on whole lines where it can. starts[] gets pages + 1 entries: page i
 * (from 0) is text[starts[i] .. starts[i + 1]). If the text needs more than
 * max_pages (at most OF_QR_MAX_PAGES), the pages cover only its start and
 * starts[pages] < len. Returns the page count, or 0 on failure. */
int of_qr_paginate(const char *text, size_t len, int width, int height, size_t *starts, int max_pages);

/* The code for page (0-based) of a text split by of_qr_paginate with the
 * same width and height. A single page is written as plain "PQ1:". */
bool of_qr_make_page(of_qr_t *qr, const char *text, const size_t *starts, int page, int pages, int width,
                     int height);

/* Draws the code centred on a 16-bit frame: light over the whole frame,
 * dark modules. stride is in pixels. */
void of_qr_draw16(const of_qr_t *qr, uint16_t *fb, int width, int height, int stride, uint16_t dark,
                  uint16_t light);

/* The same on an 8-bit indexed frame, with palette indices. */
void of_qr_draw8(const of_qr_t *qr, uint8_t *fb, int width, int height, int stride, uint8_t dark, uint8_t light);

/* The PQ1 text the last make put in its code, for tests. */
const char *of_qr_payload(void);

#ifdef __cplusplus
}
#endif

#endif /* OF_QR_H */

#ifdef OF_QR_IMPLEMENTATION
#ifndef OF_QR_IMPLEMENTED
#define OF_QR_IMPLEMENTED

#include "qrcodegen/qrcodegen_impl.h"

#define OF_DEFLATE_IMPLEMENTATION
#include "of_deflate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most an alphanumeric code holds (version 40, low error correction). */
#define OFQR_MAX_CHARS 4296
/* Text is cut to this before anything else; far more than one code holds. */
#define OFQR_MAX_TEXT (24u * 1024u)
/* Room kept for the page prefix while paginating: "PQ1 16/16:". */
#define OFQR_PAGE_PREFIX_MAX 10

static char ofqr_payload[OFQR_MAX_CHARS + 1];
static uint8_t ofqr_temp[qrcodegen_BUFFER_LEN_MAX];

static const char ofqr_base45[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";

/* prefix + base45 of bytes into ofqr_payload; false if it would not fit
 * one code even with room left for a prefix of reserve characters. */
static bool ofqr_payload_make(const char *prefix, size_t reserve, const uint8_t *bytes, size_t len) {
    size_t plen = strlen(prefix);
    size_t room = plen > reserve ? plen : reserve;
    if (room + len / 2 * 3 + (len & 1) * 2 > OFQR_MAX_CHARS) return false;
    memcpy(ofqr_payload, prefix, plen);
    char *out = ofqr_payload + plen;
    size_t i = 0;
    for (; i + 1 < len; i += 2) {
        unsigned n = (unsigned) bytes[i] * 256u + bytes[i + 1];
        *out++ = ofqr_base45[n % 45];
        *out++ = ofqr_base45[n / 45 % 45];
        *out++ = ofqr_base45[n / 2025];
    }
    if (i < len) {
        *out++ = ofqr_base45[bytes[i] % 45];
        *out++ = ofqr_base45[bytes[i] / 45];
    }
    *out = '\0';
    return true;
}

/* Whether an alphanumeric payload of chars characters fits a code of
 * max_version or lower at low error correction: the bit count qrcodegen
 * checks, without building the symbol. Every payload is alphanumeric (the
 * prefixes and base45 only use that set); qrcodegen may pick the denser
 * numeric mode for a payload of digits only, which then fits too. */
static bool ofqr_fits(size_t chars, int max_version) {
    if (chars > OFQR_MAX_CHARS) return false;
    int bits = 4 + numCharCountBits(qrcodegen_Mode_ALPHANUMERIC, max_version) +
               calcSegmentBitLength(qrcodegen_Mode_ALPHANUMERIC, chars);
    return bits >= 0 && bits <= getNumDataCodewords(max_version, qrcodegen_Ecc_LOW) * 8;
}

/* Compresses header + text + note and encodes it into qr->code within
 * max_version. reserve: payload room to keep for a longer prefix (so a fit
 * found while paginating still fits with the real prefix). With qr NULL it
 * only checks the fit: building the symbol (mask scoring above all) costs
 * far more than the compression, and searches make many tries. False if it
 * does not fit or memory ran out (*no_memory). */
static bool ofqr_encode(of_qr_t *qr, const char *prefix, size_t reserve, const char *header, const char *text,
                        size_t len, const char *note, int max_version, bool *no_memory) {
    size_t header_len = header != NULL ? strlen(header) : 0;
    size_t note_len = note != NULL ? strlen(note) : 0;
    size_t whole = header_len + len + note_len;
    char *joined = (char *) malloc(whole ? whole : 1);
    if (joined == NULL) {
        *no_memory = true;
        return false;
    }
    if (header_len) memcpy(joined, header, header_len);
    if (len) memcpy(joined + header_len, text, len);
    if (note_len) memcpy(joined + header_len + len, note, note_len);

    size_t packed_len = 0;
    uint8_t *packed = of_deflate_zlib(joined, whole, &packed_len);
    free(joined);
    if (packed == NULL) {
        *no_memory = true;
        return false;
    }
    bool fits = ofqr_payload_make(prefix, reserve, packed, packed_len);
    free(packed);
    if (!fits) return false;
    /* A reserve means "would this fit with a longer prefix": check against
     * the payload padded to that length. */
    size_t real = strlen(ofqr_payload), padded = real;
    size_t plen = strlen(prefix);
    if (reserve > plen) padded += reserve - plen;
    if (qr == NULL) return ofqr_fits(padded, max_version);
    if (padded > real) {
        if (padded > OFQR_MAX_CHARS) return false;
        static char probe[OFQR_MAX_CHARS + 1];
        memcpy(probe, ofqr_payload, real);
        memset(probe + real, '0', padded - real);
        probe[padded] = '\0';
        if (!qrcodegen_encodeText(probe, ofqr_temp, qr->code, qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN,
                                  max_version, qrcodegen_Mask_AUTO, true))
            return false;
    }
    if (!qrcodegen_encodeText(ofqr_payload, ofqr_temp, qr->code, qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN,
                              max_version, qrcodegen_Mask_AUTO, true))
        return false;
    qr->size = qrcodegen_getSize(qr->code);
    return true;
}

/* The highest version that fits the screen at this scale and border. */
static int ofqr_fitting_version(int width, int height, int scale, int border) {
    int side = (width < height ? width : height) / scale - 2 * border;
    if (side < 21) return 0;
    int version = (side - 17) / 4;
    return version > qrcodegen_VERSION_MAX ? qrcodegen_VERSION_MAX : version;
}

/* Bigger modules first: they survive a blurred or slanted photo better.
 * Always the standard four-module quiet zone: past the frame's edge is the
 * Pocket's dark bezel. */
static const int ofqr_layouts[][2] = { { 3, 4 }, { 2, 4 } };
#define OFQR_LAYOUTS ((int) (sizeof(ofqr_layouts) / sizeof(ofqr_layouts[0])))

static void ofqr_cut_note(char *note, size_t size, bool keep_end, size_t kept, size_t len) {
    snprintf(note, size, "\n(cut for the QR code: it holds the %s %u of %u bytes)\n", keep_end ? "last" : "first",
             (unsigned) kept, (unsigned) len);
}

bool of_qr_make(of_qr_t *qr, const char *header, const char *text, size_t len, bool keep_end, int width,
                int height) {
    memset(qr, 0, sizeof(*qr));
    ofqr_payload[0] = '\0';
    qr->total = len;
    qr->page = qr->pages = 1;
    bool no_memory = false;

    if (len <= OFQR_MAX_TEXT) {
        for (int i = 0; i < OFQR_LAYOUTS; i++) {
            int version = ofqr_fitting_version(width, height, ofqr_layouts[i][0], ofqr_layouts[i][1]);
            if (version == 0) continue;
            if (ofqr_encode(qr, "PQ1:", 0, header, text, len, NULL, version, &no_memory)) {
                qr->scale = ofqr_layouts[i][0];
                qr->border = ofqr_layouts[i][1];
                qr->used = len;
                return true;
            }
            if (no_memory) return false;
        }
    }

    /* Too much text: keep what fits the roomiest layout. */
    int scale = ofqr_layouts[OFQR_LAYOUTS - 1][0], border = ofqr_layouts[OFQR_LAYOUTS - 1][1];
    int version = ofqr_fitting_version(width, height, scale, border);
    if (version == 0) return false;
    size_t low = 0, high = len < OFQR_MAX_TEXT ? len : OFQR_MAX_TEXT;
    char note[96];
    size_t best = 0;
    bool any = false;
    while (low <= high) {
        size_t mid = low + (high - low) / 2;
        const char *from = keep_end ? text + len - mid : text;
        ofqr_cut_note(note, sizeof(note), keep_end, mid, len);
        if (ofqr_encode(NULL, "PQ1:", 0, header, from, mid, note, version, &no_memory)) {
            best = mid;
            any = true;
            low = mid + 1;
        } else {
            if (no_memory || mid == 0) break;
            high = mid - 1;
        }
    }
    if (!any) {
        qr->size = 0;
        return false;
    }
    /* Whole lines only: cut back to a line break if that keeps at least half. */
    size_t kept = best;
    if (keep_end) {
        const char *start = text + len - best;
        const char *brk = (const char *) memchr(start, '\n', best);
        bool at_line_start = start == text || start[-1] == '\n';
        if (!at_line_start && brk != NULL && (size_t) (brk + 1 - start) < best / 2)
            kept = (size_t) (text + len - (brk + 1));
    } else {
        while (kept > best / 2 && text[kept - 1] != '\n') kept--;
        if (kept <= best / 2) kept = best;
    }
    const char *from = keep_end ? text + len - kept : text;
    ofqr_cut_note(note, sizeof(note), keep_end, kept, len);
    if (!ofqr_encode(qr, "PQ1:", 0, header, from, kept, note, version, &no_memory)) {
        /* Less text than a fit, so this should not happen; stay with the fit if it does. */
        from = keep_end ? text + len - best : text;
        ofqr_cut_note(note, sizeof(note), keep_end, best, len);
        if (!ofqr_encode(qr, "PQ1:", 0, header, from, best, note, version, &no_memory)) {
            qr->size = 0;
            return false;
        }
        kept = best;
    }
    qr->scale = scale;
    qr->border = border;
    qr->used = kept;
    return true;
}

/* Pages are cut for the bigger modules when the screen gives them a
 * reasonably sized code (640x480 and up), else for the smaller ones. */
static int ofqr_page_layout(int width, int height) {
    return ofqr_fitting_version(width, height, ofqr_layouts[0][0], ofqr_layouts[0][1]) >= 25 ? 0
                                                                                             : OFQR_LAYOUTS - 1;
}

int of_qr_paginate(const char *text, size_t len, int width, int height, size_t *starts, int max_pages) {
    if (max_pages > OF_QR_MAX_PAGES) max_pages = OF_QR_MAX_PAGES;
    if (max_pages < 1) return 0;
    int layout = ofqr_page_layout(width, height);
    int version = ofqr_fitting_version(width, height, ofqr_layouts[layout][0], ofqr_layouts[layout][1]);
    if (version == 0) return 0;
    bool no_memory = false;
    size_t at = 0;
    int pages = 0;
    starts[0] = 0;
    while (pages < max_pages && (at < len || pages == 0)) {
        size_t rest = len - at;
        size_t low = 1, high = rest < OFQR_MAX_TEXT ? rest : OFQR_MAX_TEXT, best = 0;
        if (rest == 0) high = 0;
        /* Most pages are not the last: try the whole rest first. */
        if (ofqr_encode(NULL, "PQ1:", OFQR_PAGE_PREFIX_MAX, NULL, text + at, high, NULL, version, &no_memory)) {
            best = high;
        } else {
            if (no_memory) return 0;
            while (low <= high) {
                size_t mid = low + (high - low) / 2;
                if (ofqr_encode(NULL, "PQ1:", OFQR_PAGE_PREFIX_MAX, NULL, text + at, mid, NULL, version,
                                &no_memory)) {
                    best = mid;
                    low = mid + 1;
                } else {
                    if (no_memory) return 0;
                    high = mid - 1;
                }
            }
            if (best == 0) return 0;
            /* End on a line break if that keeps at least half the page. */
            size_t cut = best;
            while (cut > best / 2 && text[at + cut - 1] != '\n') cut--;
            /* A shorter text can compress worse: keep the cut only if it still fits. */
            if (cut > best / 2 && cut < best) {
                if (ofqr_encode(NULL, "PQ1:", OFQR_PAGE_PREFIX_MAX, NULL, text + at, cut, NULL, version,
                                &no_memory))
                    best = cut;
                else if (no_memory)
                    return 0;
            }
        }
        at += best;
        starts[++pages] = at;
        if (best == 0) break;
    }
    return pages;
}

bool of_qr_make_page(of_qr_t *qr, const char *text, const size_t *starts, int page, int pages, int width,
                     int height) {
    memset(qr, 0, sizeof(*qr));
    ofqr_payload[0] = '\0';
    if (pages < 1 || pages > OF_QR_MAX_PAGES || page < 0 || page >= pages) return false;
    char prefix[32];
    if (pages == 1) snprintf(prefix, sizeof(prefix), "PQ1:");
    else snprintf(prefix, sizeof(prefix), "PQ1 %d/%d:", page + 1, pages);
    const char *from = text + starts[page];
    size_t len = starts[page + 1] - starts[page];
    qr->total = starts[pages];
    qr->used = len;
    qr->page = page + 1;
    qr->pages = pages;
    bool no_memory = false;
    /* The page was cut to fit its paging layout; a bigger one may still fit. */
    for (int i = 0; i < OFQR_LAYOUTS; i++) {
        int version = ofqr_fitting_version(width, height, ofqr_layouts[i][0], ofqr_layouts[i][1]);
        if (version == 0) continue;
        if (ofqr_encode(qr, prefix, 0, NULL, from, len, NULL, version, &no_memory)) {
            qr->scale = ofqr_layouts[i][0];
            qr->border = ofqr_layouts[i][1];
            return true;
        }
        if (no_memory) break;
    }
    qr->size = 0;
    return false;
}

void of_qr_draw16(const of_qr_t *qr, uint16_t *fb, int width, int height, int stride, uint16_t dark,
                  uint16_t light) {
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++) fb[y * stride + x] = light;
    if (qr->size == 0) return;
    int side = qr->size * qr->scale;
    int left = (width - side) / 2, top = (height - side) / 2;
    for (int my = 0; my < qr->size; my++)
        for (int mx = 0; mx < qr->size; mx++) {
            if (!qrcodegen_getModule(qr->code, mx, my)) continue;
            uint16_t *at = fb + (top + my * qr->scale) * stride + left + mx * qr->scale;
            for (int sy = 0; sy < qr->scale; sy++)
                for (int sx = 0; sx < qr->scale; sx++) at[sy * stride + sx] = dark;
        }
}

void of_qr_draw8(const of_qr_t *qr, uint8_t *fb, int width, int height, int stride, uint8_t dark, uint8_t light) {
    for (int y = 0; y < height; y++) memset(fb + y * stride, light, (size_t) width);
    if (qr->size == 0) return;
    int side = qr->size * qr->scale;
    int left = (width - side) / 2, top = (height - side) / 2;
    for (int my = 0; my < qr->size; my++)
        for (int mx = 0; mx < qr->size; mx++) {
            if (!qrcodegen_getModule(qr->code, mx, my)) continue;
            uint8_t *at = fb + (top + my * qr->scale) * stride + left + mx * qr->scale;
            for (int sy = 0; sy < qr->scale; sy++) memset(at + sy * stride, dark, (size_t) qr->scale);
        }
}

const char *of_qr_payload(void) {
    return ofqr_payload;
}

#endif /* OF_QR_IMPLEMENTED */
#endif /* OF_QR_IMPLEMENTATION */
