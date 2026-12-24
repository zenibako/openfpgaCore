//------------------------------------------------------------------------------
// SPDX-License-Identifier: Apache-2.0
// SPDX-FileType: SOURCE
//------------------------------------------------------------------------------

/*
 * Host test for of_deflate.h, of_qr.h and of_log.h.
 *
 *   make -C src/firmware/api/test
 *
 * Every zlib stream goes back through the system zlib; every PQ1 payload is
 * base45-decoded and inflated here and compared with what went in. The codes
 * are also written as PGM images to build/, which pq1_photo_check.py reads
 * with zxing-cpp when it is installed (the same decoder a phone photo uses).
 */

#define OF_QR_IMPLEMENTATION
#include "of_qr.h"
#define OF_LOG_IMPLEMENTATION
#include "of_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static int g_pass = 0, g_fail = 0;

#define CHECK(cond, ...)                                                                                     \
    do {                                                                                                     \
        if (cond) {                                                                                          \
            g_pass++;                                                                                        \
        } else {                                                                                             \
            g_fail++;                                                                                        \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                      \
            printf(__VA_ARGS__);                                                                             \
            printf("\n");                                                                                    \
        }                                                                                                    \
    } while (0)

static const char *g_out_dir = "build";

/* ---- helpers ---------------------------------------------------------- */

static unsigned char *inflate_all(const unsigned char *z, size_t zlen, size_t *out_len) {
    size_t cap = 1u << 20;
    unsigned char *out = malloc(cap);
    uLongf got = (uLongf) cap;
    if (uncompress(out, &got, z, (uLong) zlen) != Z_OK) {
        free(out);
        return NULL;
    }
    *out_len = got;
    return out;
}

/* Decodes a payload "PQ1:..." or "PQ1 i/N:..." into text. */
static unsigned char *decode_payload(const char *payload, int *page, int *pages, size_t *len) {
    static const char set[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
    *page = *pages = 1;
    const char *data;
    if (strncmp(payload, "PQ1:", 4) == 0) {
        data = payload + 4;
    } else if (sscanf(payload, "PQ1 %d/%d:", page, pages) == 2) {
        data = strchr(payload, ':') + 1;
    } else {
        return NULL;
    }
    size_t n = strlen(data);
    unsigned char *bytes = malloc(n);
    size_t b = 0;
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = 0, mul = 1;
        size_t take = n - i >= 3 ? 3 : n - i;
        for (size_t k = 0; k < take; k++) {
            const char *at = strchr(set, data[i + k]);
            if (at == NULL || data[i + k] == '\0') {
                free(bytes);
                return NULL;
            }
            v += (unsigned) (at - set) * mul;
            mul *= 45;
        }
        if (take == 3) {
            bytes[b++] = (unsigned char) (v >> 8);
            bytes[b++] = (unsigned char) v;
        } else {
            bytes[b++] = (unsigned char) v;
        }
    }
    unsigned char *text = inflate_all(bytes, b, len);
    free(bytes);
    return text;
}

static void write_pgm(const of_qr_t *qr, const char *name, int width, int height) {
    uint16_t *fb = malloc(sizeof(uint16_t) * (size_t) width * (size_t) height);
    of_qr_draw16(qr, fb, width, height, width, 0x0000, 0x7FFF);
    char path[256];
    snprintf(path, sizeof(path), "%s/%s.pgm", g_out_dir, name);
    FILE *f = fopen(path, "wb");
    if (f != NULL) {
        fprintf(f, "P5\n%d %d\n255\n", width, height);
        for (int i = 0; i < width * height; i++) fputc(fb[i] ? 255 : 0, f);
        fclose(f);
    }
    snprintf(path, sizeof(path), "%s/%s.txt", g_out_dir, name);
    f = fopen(path, "wb");
    if (f != NULL) {
        fputs(of_qr_payload(), f);
        fclose(f);
    }
    free(fb);
}

/* A benchmark-report-shaped text of about `bytes` bytes. */
static char *make_report(size_t bytes, unsigned seed) {
    char *text = malloc(bytes + 256);
    size_t n = (size_t) sprintf(text, "=== Test benchmark, seed %u ===\n", seed);
    unsigned x = seed * 2654435761u + 1;
    int row = 0;
    while (n < bytes) {
        x = x * 1103515245u + 12345u;
        n += (size_t) sprintf(text + n, "room %3d  frame %3u.%u  logic %2u.%u  draw %2u.%u  %s\n", row++,
                              (x >> 8) % 200, (x >> 4) % 10, (x >> 12) % 40, (x >> 16) % 10, (x >> 20) % 60,
                              (x >> 24) % 10, (x & 3) ? "ok" : "slow");
    }
    n += (size_t) sprintf(text + n, OF_LOG_REPORT_END "\n");
    text[n] = '\0';
    return text;
}

/* ---- tests ------------------------------------------------------------ */

static void test_deflate(void) {
    const size_t sizes[] = { 0, 1, 2, 3, 100, 5000, 70000, 300000 };
    for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        for (int kind = 0; kind < 3; kind++) {
            size_t len = sizes[s];
            unsigned char *in = malloc(len + 1);
            unsigned x = 7;
            for (size_t i = 0; i < len; i++) {
                x = x * 1103515245u + 12345u;
                in[i] = kind == 0 ? (unsigned char) (x >> 16)               /* noise */
                      : kind == 1 ? (unsigned char) "abcab\n"[(x >> 20) % 6] /* few symbols */
                                  : (unsigned char) 'z';                     /* one long run */
            }
            size_t zlen = 0, back_len = 0;
            uint8_t *z = of_deflate_zlib(in, len, &zlen);
            CHECK(z != NULL, "deflate %zu/%d returned NULL", len, kind);
            unsigned char *back = z ? inflate_all(z, zlen, &back_len) : NULL;
            CHECK(back != NULL && back_len == len && memcmp(back, in, len) == 0, "deflate round trip %zu/%d", len,
                  kind);
            free(back);
            free(z);
            free(in);
        }
    }
    /* Close to zlib's best on report text (the QR budget depends on it). */
    char *report = make_report(5700, 1);
    size_t len = strlen(report), zlen = 0;
    uint8_t *z = of_deflate_zlib(report, len, &zlen);
    uLongf best = compressBound((uLong) len);
    unsigned char *ref = malloc(best);
    compress2(ref, &best, (const Bytef *) report, (uLong) len, 9);
    printf("deflate: report %zu bytes -> %zu (zlib -9: %lu)\n", len, zlen, (unsigned long) best);
    CHECK(zlen <= best + best / 10, "deflate more than 10%% over zlib -9: %zu vs %lu", zlen, (unsigned long) best);
    free(ref);
    free(z);
    free(report);
}

/* The fit check the searches use agrees with building the code, at every
 * version and on both sides of its capacity. */
static void test_qr_fits(void) {
    static char text[OFQR_MAX_CHARS + 2];
    static uint8_t temp[qrcodegen_BUFFER_LEN_MAX], code[qrcodegen_BUFFER_LEN_MAX];
    memset(text, 'A', sizeof(text) - 1);
    for (int version = 1; version <= 40; version++) {
        /* The most characters qrcodegen itself puts in this version. */
        int capacity = 0, high = OFQR_MAX_CHARS + 1;
        while (capacity < high) {
            int n = capacity + (high - capacity + 1) / 2;
            text[n] = '\0';
            bool built = qrcodegen_encodeText(text, temp, code, qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN, version,
                                              qrcodegen_Mask_0, false);
            text[n] = 'A';
            if (built) capacity = n;
            else high = n - 1;
        }
        for (int n = capacity - 2; n <= capacity + 2; n++) {
            if (n < 0) continue;
            CHECK(ofqr_fits((size_t) n, version) == (n <= capacity), "fit check, version %d, %d chars (capacity %d)",
                  version, n, capacity);
        }
    }
}

static void test_qr_whole(void) {
    static of_qr_t qr;
    char *report = make_report(5700, 2);
    size_t len = strlen(report);
    CHECK(of_qr_make(&qr, NULL, report, len, false, 640, 480), "make 5.7 KB report at 640x480");
    CHECK(qr.scale == 3 && qr.used == len && qr.pages == 1, "whole report at 3 px: scale %d used %zu/%zu",
          qr.scale, qr.used, len);
    CHECK(qr.size * qr.scale + 2 * qr.border * qr.scale <= 480, "fits 480 px: %d modules", qr.size);
    CHECK(strncmp(of_qr_payload(), "PQ1:", 4) == 0, "plain PQ1 prefix");
    int page, pages;
    size_t back_len = 0;
    unsigned char *back = decode_payload(of_qr_payload(), &page, &pages, &back_len);
    CHECK(back != NULL && back_len == len && memcmp(back, report, len) == 0, "whole report decodes");
    write_pgm(&qr, "whole-640x480", 640, 480);
    free(back);

    /* Header goes in front and is kept. */
    CHECK(of_qr_make(&qr, "Test log, header\n", report, 300, false, 640, 480), "make with header");
    back = decode_payload(of_qr_payload(), &page, &pages, &back_len);
    CHECK(back != NULL && back_len == 17 + 300 && memcmp(back, "Test log, header\n", 17) == 0 &&
              memcmp(back + 17, report, 300) == 0,
          "header + text decode");
    free(back);
    free(report);
}

static void test_qr_cut(void) {
    static of_qr_t qr;
    char *report = make_report(20000, 3);
    size_t len = strlen(report);
    for (int keep_end = 0; keep_end < 2; keep_end++) {
        CHECK(of_qr_make(&qr, NULL, report, len, keep_end, 320, 240), "make cut code, keep_end %d", keep_end);
        CHECK(qr.scale == 2 && qr.used > 0 && qr.used < len, "cut at 2 px: scale %d used %zu", qr.scale, qr.used);
        int page, pages;
        size_t back_len = 0;
        unsigned char *back = decode_payload(of_qr_payload(), &page, &pages, &back_len);
        const char *want = keep_end ? report + len - qr.used : report;
        CHECK(back != NULL && back_len > qr.used && memcmp(back, want, qr.used) == 0, "cut code holds its part");
        CHECK(back != NULL && strstr((const char *) back + qr.used, "cut for the QR code") != NULL, "cut note");
        CHECK(want[qr.used - 1] == '\n' || keep_end, "keep-start cut ends on a line");
        CHECK(!keep_end || want == report || want[-1] == '\n', "keep-end cut starts on a line");
        if (keep_end) write_pgm(&qr, "cut-320x240", 320, 240);
        free(back);
    }
    free(report);
}

static void test_qr_pages(void) {
    static of_qr_t qr;
    char *report = make_report(20000, 4);
    size_t len = strlen(report);
    const int sizes[][2] = { { 640, 480 }, { 320, 240 }, { 178, 178 } };
    for (int s = 0; s < 3; s++) {
        int w = sizes[s][0], h = sizes[s][1];
        size_t starts[OF_QR_MAX_PAGES + 1];
        int pages = of_qr_paginate(report, len, w, h, starts, OF_QR_MAX_PAGES);
        printf("pages: %zu bytes at %dx%d -> %d pages\n", len, w, h, pages);
        bool capped = pages == OF_QR_MAX_PAGES;
        CHECK(pages > 1 && (starts[pages] == len || capped), "paginate %dx%d: %d pages to %zu", w, h, pages,
              pages ? starts[pages] : 0);
        size_t covered = pages ? starts[pages] : 0;
        size_t joined = 0;
        char *all = malloc(len + 1);
        for (int p = 0; p < pages; p++) {
            CHECK(of_qr_make_page(&qr, report, starts, p, pages, w, h), "make page %d/%d", p + 1, pages);
            int page, count;
            size_t back_len = 0;
            unsigned char *back = decode_payload(of_qr_payload(), &page, &count, &back_len);
            CHECK(back != NULL && page == p + 1 && count == pages, "page %d prefix %s", p + 1, of_qr_payload());
            CHECK(qr.size * qr.scale + 2 * qr.border * qr.scale <= h, "page fits the screen");
            if (back != NULL) {
                memcpy(all + joined, back, back_len);
                joined += back_len;
            }
            if (p + 1 < pages) CHECK(report[starts[p + 1] - 1] == '\n', "page %d ends on a line", p + 1);
            if (s == 1 && p < 2) {
                char name[32];
                snprintf(name, sizeof(name), "page%d-320x240", p + 1);
                write_pgm(&qr, name, w, h);
            }
            free(back);
        }
        CHECK(joined == covered && memcmp(all, report, covered) == 0, "pages join to the text at %dx%d", w, h);
        free(all);
    }
    /* One page: plain prefix, readable by the old decoders. */
    size_t starts[OF_QR_MAX_PAGES + 1];
    int pages = of_qr_paginate(report, 500, 640, 480, starts, OF_QR_MAX_PAGES);
    CHECK(pages == 1 && of_qr_make_page(&qr, report, starts, 0, 1, 640, 480) &&
              strncmp(of_qr_payload(), "PQ1:", 4) == 0,
          "single page is plain PQ1");
    /* Too few pages allowed: they cover the start only. */
    pages = of_qr_paginate(report, len, 320, 240, starts, 2);
    CHECK(pages == 2 && starts[2] < len, "max_pages caps the pages");
    free(report);
}

static const of_log_file_t g_file_template = {
    .path = NULL,
    .marker = "Test log",
    .file_line = "Test log file: reports from earlier runs, the end of the last log, then this run\n\n",
    .run_line = "Test log, this run\n",
    .slot_bytes = 256 * 1024,
};

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    char *text = malloc(512 * 1024);
    *len = fread(text, 1, 512 * 1024 - 1, f);
    text[*len] = '\0';
    fclose(f);
    return text;
}

/* Run 1 of the log test: a log with one report, saved twice. */
static void test_log_run1(const char *path) {
    of_log_file_t file = g_file_template;
    file.path = path;
    remove(path);
    of_log_puts("boot\n");
    of_log_printf("loaded %d rooms\n", 42);
    size_t len;
    bool keep_end;
    const char *qr_text = of_log_qr_text(&len, &keep_end);
    CHECK(keep_end && len == strlen("boot\nloaded 42 rooms\n") && qr_text != NULL, "no report: QR holds the log");
    char *report = make_report(2000, 5);
    of_log_puts(report);
    of_log_puts("=== unfinished report\nline\n");
    qr_text = of_log_qr_text(&len, &keep_end);
    CHECK(!keep_end && len == strlen(report) && memcmp(qr_text, report, len) == 0, "QR holds the last report");
    CHECK(of_log_save(&file), "first save");
    of_log_puts("after the first save\n");
    CHECK(of_log_save(&file), "second save");
    size_t file_len;
    char *saved = read_file(path, &file_len);
    CHECK(saved != NULL && strncmp(saved, file.file_line, strlen(file.file_line)) == 0, "file starts with its line");
    CHECK(saved != NULL && strstr(saved, "after the first save\n") != NULL, "second save has the newer log");
    CHECK(saved != NULL && strlen(saved) + 1 == file_len, "file ends with one NUL");
    /* No earlier runs: the file holds this run once. */
    const char *first = saved ? strstr(saved, report) : NULL;
    CHECK(first != NULL && strstr(first + 1, report) == NULL, "report in the file once");
    free(saved);
    free(report);
}

/* Run 2 (a new process, as a new run is): earlier reports are kept whole. */
static void test_log_run2(const char *path) {
    of_log_file_t file = g_file_template;
    file.path = path;
    of_log_puts("second run boot\n");
    {
        /* One write of half the history or more keeps its end, and counts as a cut. */
        size_t big_len = OF_LOG_HISTORY_BYTES / 2 + 100;
        char *big = malloc(big_len);
        memset(big, 'x', big_len);
        big[big_len - 1] = '\n';
        of_log_write(big, big_len);
        bool big_cut;
        size_t kept;
        of_log_text(&kept, &big_cut);
        CHECK(big_cut && kept == strlen("second run boot\n") + OF_LOG_HISTORY_BYTES / 2, "oversized write cut");
        free(big);
    }
    for (int i = 0; i < 3000; i++) of_log_printf("filler line %d of a long second run\n", i);
    bool cut;
    size_t len;
    of_log_text(&len, &cut);
    CHECK(cut && len <= OF_LOG_HISTORY_BYTES, "history drops its older half when full (%zu)", len);
    CHECK(of_log_save(&file), "run 2 save");
    size_t file_len;
    char *saved = read_file(path, &file_len);
    char *report = make_report(2000, 5);
    CHECK(saved != NULL && strstr(saved, report) != NULL, "earlier run's report kept whole");
    CHECK(saved != NULL && strstr(saved, "after the first save\n") != NULL, "end of the earlier log kept");
    CHECK(saved != NULL && strstr(saved, "no longer fitted and was dropped") != NULL, "cut noted");
    /* The unfinished report is only in the earlier log's end, after the kept reports. */
    const char *unfinished = saved ? strstr(saved, "=== unfinished report") : NULL;
    CHECK(unfinished == NULL || unfinished > strstr(saved, report), "unfinished report not kept as a report");
    const char *first = saved ? strstr(saved, report) : NULL;
    CHECK(first != NULL && strstr(first + 1, report) == NULL, "earlier report kept once, not twice");
    /* A slot smaller than what is kept: the file fits it, and ends with this run's end. */
    of_log_file_t small = file;
    char small_path[300];
    snprintf(small_path, sizeof(small_path), "%s.small", path);
    small.path = small_path;
    small.slot_bytes = 16 * 1024;
    FILE *copy = fopen(small_path, "wb");
    if (copy != NULL && saved != NULL) {
        fwrite(saved, 1, strlen(saved), copy);
        fclose(copy);
    }
    CHECK(of_log_save(&small), "save to a small slot");
    size_t small_len = 0;
    char *small_saved = read_file(small_path, &small_len);
    const char *tail = "filler line 2999 of a long second run\n";
    CHECK(small_saved != NULL && small_len <= small.slot_bytes, "small slot not overrun: %zu", small_len);
    CHECK(small_saved != NULL && small_len > strlen(tail) &&
              memcmp(small_saved + small_len - 1 - strlen(tail), tail, strlen(tail)) == 0 &&
              small_saved[small_len - 1] == '\0',
          "small slot keeps this run's end and the NUL");
    free(small_saved);
    free(report);
    free(saved);
}

/* Earlier reports over the budget: the oldest go whole, the rest stay whole. */
static void test_log_keep_earlier(void) {
    char *a = make_report(14400, 11), *b = make_report(14400, 12), *c = make_report(7200, 13);
    size_t la = strlen(a), lb = strlen(b), lc = strlen(c), filler = 60000;
    char *text = malloc(la + lb + lc + filler + 1);
    size_t n = 0;
    memcpy(text + n, a, la), n += la;
    memcpy(text + n, b, lb), n += lb;
    memcpy(text + n, c, lc), n += lc;
    for (size_t i = 0; i < filler; i++) text[n++] = (i % 60 == 59) ? '\n' : 'f';
    size_t kept_len = 0;
    char *kept = oflog_keep_earlier(text, n, &kept_len);
    CHECK(kept != NULL, "keep earlier");
    if (kept != NULL) {
        CHECK(memcmp(kept, b, lb) == 0 && memcmp(kept + lb, c, lc) == 0, "two newest reports kept whole, in order");
        size_t found = 0;
        CHECK(of_log_find_last_report(kept, kept_len, &found) != NULL && found == lc, "last report found");
        char *head = strndup(a, 40);
        CHECK(strstr(kept, head) == NULL, "oldest report dropped whole");
        free(head);
    }
    free(kept);
    free(text);
    free(a);
    free(b);
    free(c);
}

int main(int argc, char **argv) {
    if (argc > 1) g_out_dir = argv[1];
    char path[256];
    snprintf(path, sizeof(path), "%s/test_log.sav", g_out_dir);
    if (argc > 2 && strcmp(argv[2], "run2") == 0) {
        test_log_run2(path);
    } else {
        test_deflate();
        test_qr_fits();
    test_qr_whole();
        test_qr_cut();
        test_qr_pages();
        test_log_keep_earlier();
        test_log_run1(path);
        char cmd[600];
        snprintf(cmd, sizeof(cmd), "\"%s\" \"%s\" run2", argv[0], g_out_dir);
        CHECK(system(cmd) == 0, "run 2 passed");
    }
    printf("=== Results: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail != 0;
}
