//------------------------------------------------------------------------------
// SPDX-License-Identifier: Apache-2.0
// SPDX-FileType: SOURCE
//------------------------------------------------------------------------------

/*
 * of_log.h -- an app's log, kept in memory, saved to a save slot, and
 * picked apart for a QR code (of_qr.h).
 *
 * The shared half of every port's "Save log to SD card" and "Show log as QR
 * code" menu items. The port feeds it (of_log_write / of_log_printf, or its
 * own logger calling of_log_write), and calls of_log_save from its menu,
 * its benchmark end and its crash screen. Drawing the screens stays in the
 * port, which owns its video mode and font; of_qr.h does the code itself.
 *
 * Reports: a benchmark report is the text from a line starting "=== " up to
 * and with a line "--- end of report ---". of_log_save keeps every whole
 * report from earlier runs in the file, and of_log_qr_text picks the last
 * one for the QR code.
 *
 * The save file: a core can only write its save slots, and the Pocket
 * copies them back to the card when the core is left through the Analogue
 * menu. So the port gives the log a save slot of its own in data.json
 * (named "Log"), and passes its file name here. The file is text, ended by
 * a NUL:
 *
 *     <file_line>                         (marks the slot as holding a log)
 *     <every whole report from earlier runs>
 *     <the end of the earlier log>
 *     <run_line>
 *     <this run's log>
 *
 * Header-only, so ports that stage only the SDK's headers get it: define
 * OF_LOG_IMPLEMENTATION in exactly one C file before including this header.
 * OF_LOG_HISTORY_BYTES (default 64 KB) sets how much of this run is kept;
 * when it fills up, the older half goes and the saved log says so.
 */

#ifndef OF_LOG_H
#define OF_LOG_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OF_LOG_REPORT_END "--- end of report ---"

/* Adds text to the log (and, with echo on, to stdout). */
void of_log_write(const char *text, size_t len);
void of_log_puts(const char *text);
void of_log_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));

/* Echo to stdout (the OS console) as well; off by default. On the Pocket a
 * console line costs about 20 ms once the app has its own video mode. */
void of_log_set_echo(bool on);

/* This run's log as kept: its start was dropped if *cut. */
const char *of_log_text(size_t *len, bool *cut);

/* The last whole report in text[0..len), or NULL; *report_len gets its size. */
const char *of_log_find_last_report(const char *text, size_t len, size_t *report_len);

/* What a QR code of the log should hold: the last whole report if there is
 * one (*keep_end false: cut it from its end), else the whole log (*keep_end
 * true: the end matters most). */
const char *of_log_qr_text(size_t *len, bool *keep_end);

typedef struct {
    const char *path;      /* the Log slot's file name, e.g. "myapp_log.sav" */
    const char *marker;    /* every file this app wrote starts with it, e.g. "MyApp log" */
    const char *file_line; /* first line(s) of the file; must start with marker */
    const char *run_line;  /* line before this run's log */
    size_t slot_bytes;     /* the slot's size in data.json */
} of_log_file_t;

/* Writes the file described above. Earlier runs are read from the slot on
 * the first save of a run; later saves in the same run replace only this
 * run's part. Returns false if the file could not be written. */
bool of_log_save(const of_log_file_t *file);

#ifdef __cplusplus
}
#endif

#endif /* OF_LOG_H */

#ifdef OF_LOG_IMPLEMENTATION
#ifndef OF_LOG_IMPLEMENTED
#define OF_LOG_IMPLEMENTED

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef OF_LOG_HISTORY_BYTES
#define OF_LOG_HISTORY_BYTES (64u * 1024u)
#endif
/* Of the earlier file: reports kept whole up to this much, then this much of its end. */
#define OFLOG_REPORTS (24u * 1024u)
#define OFLOG_EARLIER (48u * 1024u)

static char oflog_history[OF_LOG_HISTORY_BYTES];
static size_t oflog_len = 0;
static bool oflog_cut = false;
static bool oflog_echo = false;

void of_log_set_echo(bool on) {
    oflog_echo = on;
}

void of_log_write(const char *text, size_t len) {
    if (oflog_echo) fwrite(text, 1, len, stdout);
    if (len >= OF_LOG_HISTORY_BYTES / 2) { /* keep only its end */
        text += len - OF_LOG_HISTORY_BYTES / 2;
        len = OF_LOG_HISTORY_BYTES / 2;
        oflog_cut = true;
    }
    if (oflog_len + len > OF_LOG_HISTORY_BYTES) {
        /* Drop the older half, from the start of a line. */
        size_t from = OF_LOG_HISTORY_BYTES / 2;
        while (from < oflog_len && oflog_history[from - 1] != '\n') from++;
        memmove(oflog_history, oflog_history + from, oflog_len - from);
        oflog_len -= from;
        oflog_cut = true;
    }
    memcpy(oflog_history + oflog_len, text, len);
    oflog_len += len;
}

void of_log_puts(const char *text) {
    of_log_write(text, strlen(text));
}

void of_log_printf(const char *format, ...) {
    char text[256];
    va_list va;
    va_start(va, format);
    int n = vsnprintf(text, sizeof(text), format, va);
    va_end(va);
    if (n < 0) return;
    of_log_write(text, (size_t) n < sizeof(text) ? (size_t) n : sizeof(text) - 1);
}

const char *of_log_text(size_t *len, bool *cut) {
    if (len) *len = oflog_len;
    if (cut) *cut = oflog_cut;
    return oflog_history;
}

/* The report starting at text[at], if whole: its size up to and with the end
 * line's newline, else 0. */
static size_t oflog_report_at(const char *text, size_t len, size_t at) {
    static const char end_line[] = OF_LOG_REPORT_END;
    const size_t end_len = sizeof(end_line) - 1;
    for (size_t i = at + 4; i + end_len <= len; i++) {
        if (text[i - 1] != '\n') continue;
        if (i + 4 <= len && memcmp(text + i, "=== ", 4) == 0) return 0; /* another report began first */
        if (memcmp(text + i, end_line, end_len) != 0) continue;
        size_t stop = i + end_len;
        if (stop < len && text[stop] == '\n') stop++;
        return stop - at;
    }
    return 0;
}

static bool oflog_report_start(const char *text, size_t len, size_t at) {
    return at + 4 <= len && memcmp(text + at, "=== ", 4) == 0 && (at == 0 || text[at - 1] == '\n');
}

const char *of_log_find_last_report(const char *text, size_t len, size_t *report_len) {
    const char *found = NULL;
    for (size_t at = 0; at < len; at++) {
        if (!oflog_report_start(text, len, at)) continue;
        size_t size = oflog_report_at(text, len, at);
        if (size == 0) continue;
        found = text + at;
        *report_len = size;
        at += size - 1;
    }
    return found;
}

const char *of_log_qr_text(size_t *len, bool *keep_end) {
    size_t report_len = 0;
    const char *report = of_log_find_last_report(oflog_history, oflog_len, &report_len);
    if (report != NULL) {
        *len = report_len;
        *keep_end = false;
        return report;
    }
    *len = oflog_len;
    *keep_end = true;
    return oflog_history;
}

/* Every whole report in text (the newest that fit OFLOG_REPORTS, oldest
 * dropped whole), then its end: what a new file keeps of an earlier one.
 * malloc'd; NULL if memory ran out. */
#define OFLOG_MAX_KEPT 64
static char *oflog_keep_earlier(const char *text, size_t len, size_t *kept_len) {
    /* Reports, a newline each that lacks one, a blank line, then the end. */
    char *kept = (char *) malloc(OFLOG_REPORTS + OFLOG_MAX_KEPT + 1 + OFLOG_EARLIER);
    if (kept == NULL) return NULL;
    /* The end of the earlier log is kept as it is; reports inside it are not copied twice. */
    size_t from = len > OFLOG_EARLIER ? len - OFLOG_EARLIER : 0;
    while (from > 0 && from < len && text[from - 1] != '\n') from++;
    /* Each kept report's place in text, oldest first. */
    size_t at_of[OFLOG_MAX_KEPT], size_of[OFLOG_MAX_KEPT];
    int count = 0;
    size_t total = 0;
    for (size_t at = 0; at < from; at++) {
        if (!oflog_report_start(text, len, at)) continue;
        size_t size = oflog_report_at(text, len, at);
        if (size == 0 || size > OFLOG_REPORTS) continue;
        /* A report can be in the file twice: kept by an earlier save, and in the log it came from. */
        bool seen = false;
        for (int k = 0; k < count && !seen; k++)
            seen = size_of[k] == size && memcmp(text + at_of[k], text + at, size) == 0;
        if (seen) continue;
        /* Make room by dropping the oldest reports, whole. */
        while (count > 0 && (total + size > OFLOG_REPORTS || count == OFLOG_MAX_KEPT)) {
            total -= size_of[0];
            memmove(at_of, at_of + 1, sizeof(at_of[0]) * (size_t) (count - 1));
            memmove(size_of, size_of + 1, sizeof(size_of[0]) * (size_t) (count - 1));
            count--;
        }
        at_of[count] = at;
        size_of[count++] = size;
        total += size;
        at += size - 1;
    }
    size_t n = 0;
    for (int k = 0; k < count; k++) {
        memcpy(kept + n, text + at_of[k], size_of[k]);
        n += size_of[k];
        if (kept[n - 1] != '\n') kept[n++] = '\n';
    }
    if (n > 0) kept[n++] = '\n';
    memcpy(kept + n, text + from, len - from);
    n += len - from;
    *kept_len = n;
    return kept;
}

bool of_log_save(const of_log_file_t *file) {
    static char *earlier = NULL;
    static size_t earlier_len = 0;
    static bool earlier_read = false;
    if (!earlier_read) {
        earlier_read = true;
        FILE *old = fopen(file->path, "rb");
        char *text = old != NULL ? (char *) malloc(file->slot_bytes + 1) : NULL;
        if (text != NULL) {
            /* In pieces: one read for more than the slot holds came back empty on the Pocket. */
            size_t got = 0;
            while (got < file->slot_bytes) {
                size_t want = file->slot_bytes - got;
                size_t piece = fread(text + got, 1, want < 4096 ? want : 4096, old);
                if (piece == 0) break;
                got += piece;
            }
            text[got] = '\0';
            size_t len = strlen(text); /* the text ends at the first NUL */
            /* A slot never written, or holding something else, reads as anything at all. */
            size_t marker_len = strlen(file->marker);
            if (len > marker_len && strncmp(text, file->marker, marker_len) == 0) {
                /* Leave out the earlier file's own first line(s). */
                size_t skip = strlen(file->file_line);
                if (skip > len || strncmp(text, file->file_line, skip) != 0) skip = 0;
                earlier = oflog_keep_earlier(text + skip, len - skip, &earlier_len);
            }
            free(text);
        }
        if (old != NULL) fclose(old);
    }

    /* Fit the slot (the OS refuses writes past it, which would lose this
     * run's end): this run's log comes first, then as much of the earlier
     * part's end as still fits. */
    static const char cut[] = "(the start of this run's log no longer fitted and was dropped)\n";
    size_t fixed = strlen(file->file_line) + strlen(file->run_line) + (sizeof(cut) - 1) + 1 /* NUL */;
    if (fixed >= file->slot_bytes) return false;
    size_t room = file->slot_bytes - fixed;
    const char *history = oflog_history;
    size_t history_len = oflog_len;
    bool history_cut = oflog_cut;
    if (history_len > room) {
        history += history_len - room;
        history_len = room;
        while (history_len > 0 && history[-1] != '\n') {
            history++;
            history_len--;
        }
        history_cut = true;
    }
    room -= history_len;
    const char *before = earlier;
    size_t before_len = earlier != NULL ? earlier_len : 0;
    if (before_len > 0 && before_len + 2 > room) { /* + its closing newline and blank line */
        size_t keep = room > 2 ? room - 2 : 0;
        before += before_len - keep;
        before_len = keep;
        while (before_len > 0 && before[-1] != '\n') {
            before++;
            before_len--;
        }
    }

    FILE *out = fopen(file->path, "wb");
    if (out == NULL) return false;
    bool ok = fputs(file->file_line, out) >= 0;
    if (before_len > 0) {
        ok = ok && fwrite(before, 1, before_len, out) == before_len;
        if (before[before_len - 1] != '\n') ok = ok && fputc('\n', out) != EOF;
        ok = ok && fputs("\n", out) >= 0;
    }
    ok = ok && fputs(file->run_line, out) >= 0;
    if (history_cut) ok = ok && fputs(cut, out) >= 0;
    ok = ok && fwrite(history, 1, history_len, out) == history_len;
    /* Text ends here; whatever the slot held past it is cut off for a reader that stops at the NUL. */
    ok = ok && fputc('\0', out) != EOF;
    return fclose(out) == 0 && ok;
}

#endif /* OF_LOG_IMPLEMENTED */
#endif /* OF_LOG_IMPLEMENTATION */
