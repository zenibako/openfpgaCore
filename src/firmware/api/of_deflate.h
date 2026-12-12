//------------------------------------------------------------------------------
// SPDX-License-Identifier: Apache-2.0
// SPDX-FileType: SOURCE
//------------------------------------------------------------------------------

/*
 * of_deflate.h -- a small zlib (RFC 1950 / 1951) writer.
 *
 * Enough compression for text (logs, benchmark reports) to fit a QR code:
 * LZ77 over a 32 KB window with hash chains, then dynamic Huffman blocks.
 * Any inflate reads the output (Python's zlib.decompress, miniz, zlib).
 * There is no reader here; nothing on the device needs one.
 *
 * Header-only, so ports that stage only the SDK's headers get it. Define
 * OF_DEFLATE_IMPLEMENTATION in exactly one C file before including this
 * header (of_qr.h does that for you with OF_QR_IMPLEMENTATION).
 *
 * Works on the Pocket and on the desktop (OF_PC) build alike: it only uses
 * malloc/realloc/free and memset.
 */

#ifndef OF_DEFLATE_H
#define OF_DEFLATE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Compresses len bytes into a zlib stream. Returns a malloc'd buffer the
 * caller frees, with its size in *out_len, or NULL if memory ran out.
 * Uses about 230 KB of working memory while it runs. */
uint8_t *of_deflate_zlib(const void *data, size_t len, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* OF_DEFLATE_H */

#ifdef OF_DEFLATE_IMPLEMENTATION
#ifndef OF_DEFLATE_IMPLEMENTED
#define OF_DEFLATE_IMPLEMENTED

#include <stdlib.h>
#include <string.h>

#define OFD_WINDOW     32768
#define OFD_HASH_BITS  13
#define OFD_MAX_CHAIN  256
#define OFD_MAX_MATCH  258
#define OFD_BLOCK_SYMS 16384
#define OFD_LAZY_BELOW 32 /* matches this long are taken without looking one byte on */

typedef struct {
    uint8_t *buf;
    size_t len, cap;
    uint32_t bits;
    int nbits;
    int oom;
} ofd_out_t;

static const uint16_t ofd_lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t ofd_lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                      3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t ofd_dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
                                        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
                                        6145, 8193, 12289, 16385, 24577 };
static const uint8_t ofd_dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
                                      6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static void ofd_byte(ofd_out_t *o, uint8_t b) {
    if (o->oom) return;
    if (o->len == o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 1024;
        uint8_t *grown = (uint8_t *) realloc(o->buf, cap);
        if (grown == NULL) {
            o->oom = 1;
            return;
        }
        o->buf = grown;
        o->cap = cap;
    }
    o->buf[o->len++] = b;
}

/* LSB first, as deflate packs everything but Huffman codes (which are
 * stored bit-reversed so they can go through here too). n <= 16. */
static void ofd_bits(ofd_out_t *o, uint32_t value, int n) {
    o->bits |= value << o->nbits;
    o->nbits += n;
    while (o->nbits >= 8) {
        ofd_byte(o, (uint8_t) o->bits);
        o->bits >>= 8;
        o->nbits -= 8;
    }
}

static int ofd_length_code(int len) {
    int i = 28;
    while (ofd_lbase[i] > len) i--;
    return i;
}

static int ofd_dist_code(int dist) {
    int i = 29;
    while (ofd_dbase[i] > dist) i--;
    return i;
}

/* Huffman code lengths for n symbols, none longer than limit. Every used
 * symbol gets a length; at least two symbols always do, so each code is
 * complete. When the tree is too deep the counts are halved and it is
 * built again: n is at most 286, so the plain O(n^2) build is fine. */
static void ofd_lengths(const uint32_t *count, int n, int limit, uint8_t *len) {
    uint32_t freq[286];
    uint32_t weight[2 * 286];
    int16_t parent[2 * 286];
    int16_t symbol[286];
    uint8_t alive[2 * 286];
    int used = 0;
    for (int i = 0; i < n; i++) {
        freq[i] = count[i];
        if (freq[i]) used++;
    }
    for (int i = 0; i < n && used < 2; i++)
        if (!freq[i]) {
            freq[i] = 1;
            used++;
        }
    for (;;) {
        int nodes = 0;
        for (int i = 0; i < n; i++) {
            len[i] = 0;
            if (!freq[i]) continue;
            weight[nodes] = freq[i];
            symbol[nodes] = (int16_t) i;
            parent[nodes] = -1;
            alive[nodes] = 1;
            nodes++;
        }
        int leaves = nodes, left = nodes;
        while (left > 1) {
            int a = -1, b = -1;
            for (int i = 0; i < nodes; i++) {
                if (!alive[i]) continue;
                if (a < 0 || weight[i] < weight[a]) {
                    b = a;
                    a = i;
                } else if (b < 0 || weight[i] < weight[b]) {
                    b = i;
                }
            }
            weight[nodes] = weight[a] + weight[b];
            parent[nodes] = -1;
            alive[nodes] = 1;
            parent[a] = parent[b] = (int16_t) nodes;
            alive[a] = alive[b] = 0;
            nodes++;
            left--;
        }
        int deepest = 0;
        for (int i = 0; i < leaves; i++) {
            int depth = 0;
            for (int at = i; parent[at] >= 0; at = parent[at]) depth++;
            len[symbol[i]] = (uint8_t) depth;
            if (depth > deepest) deepest = depth;
        }
        if (deepest <= limit) return;
        for (int i = 0; i < n; i++)
            if (freq[i]) freq[i] = (freq[i] + 1) / 2;
    }
}

/* Canonical codes (RFC 1951 3.2.2), bit-reversed for ofd_bits. */
static void ofd_codes(const uint8_t *len, int n, uint16_t *code) {
    int count[16] = { 0 }, next[16] = { 0 };
    for (int i = 0; i < n; i++) count[len[i]]++;
    count[0] = 0;
    int c = 0;
    for (int bits = 1; bits < 16; bits++) {
        c = (c + count[bits - 1]) << 1;
        next[bits] = c;
    }
    for (int i = 0; i < n; i++) {
        if (!len[i]) continue;
        unsigned v = (unsigned) next[len[i]]++, r = 0;
        for (int k = 0; k < len[i]; k++) r = (r << 1) | ((v >> k) & 1u);
        code[i] = (uint16_t) r;
    }
}

/* One dynamic-Huffman block of symbols: dist[i] == 0 means sym[i] is a
 * literal byte, otherwise a match of length sym[i] at that distance. */
static void ofd_block(ofd_out_t *o, const uint16_t *sym, const uint16_t *dist, int count, int final) {
    uint32_t lfreq[286] = { 0 }, dfreq[30] = { 0 }, cfreq[19] = { 0 };
    for (int i = 0; i < count; i++) {
        if (dist[i] == 0) {
            lfreq[sym[i]]++;
        } else {
            lfreq[257 + ofd_length_code(sym[i])]++;
            dfreq[ofd_dist_code(dist[i])]++;
        }
    }
    lfreq[256]++;

    uint8_t llen[286], dlen[30], clen[19];
    uint16_t lcode[286], dcode[30], ccode[19];
    ofd_lengths(lfreq, 286, 15, llen);
    ofd_lengths(dfreq, 30, 15, dlen);
    int hlit = 286, hdist = 30;
    while (hlit > 257 && !llen[hlit - 1]) hlit--;
    while (hdist > 1 && !dlen[hdist - 1]) hdist--;

    /* The two length lists, run-length coded with symbols 16/17/18. */
    uint8_t all[286 + 30], rsym[286 + 30], rextra[286 + 30];
    memcpy(all, llen, (size_t) hlit);
    memcpy(all + hlit, dlen, (size_t) hdist);
    int total = hlit + hdist, runs = 0;
    for (int i = 0; i < total;) {
        int v = all[i], run = 1;
        while (i + run < total && all[i + run] == v) run++;
        if (v == 0 && run >= 3) {
            int r = run > 138 ? 138 : run;
            rsym[runs] = (uint8_t) (r >= 11 ? 18 : 17);
            rextra[runs] = (uint8_t) (r >= 11 ? r - 11 : r - 3);
            cfreq[rsym[runs++]]++;
            i += r;
        } else if (v != 0 && run >= 4) {
            rsym[runs] = (uint8_t) v;
            rextra[runs] = 0;
            cfreq[rsym[runs++]]++;
            int r = run - 1 > 6 ? 6 : run - 1;
            rsym[runs] = 16;
            rextra[runs] = (uint8_t) (r - 3);
            cfreq[rsym[runs++]]++;
            i += 1 + r;
        } else {
            rsym[runs] = (uint8_t) v;
            rextra[runs] = 0;
            cfreq[rsym[runs++]]++;
            i++;
        }
    }
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    ofd_lengths(cfreq, 19, 7, clen);
    int hclen = 19;
    while (hclen > 4 && !clen[order[hclen - 1]]) hclen--;
    ofd_codes(llen, 286, lcode);
    ofd_codes(dlen, 30, dcode);
    ofd_codes(clen, 19, ccode);

    ofd_bits(o, (uint32_t) final, 1);
    ofd_bits(o, 2, 2);
    ofd_bits(o, (uint32_t) (hlit - 257), 5);
    ofd_bits(o, (uint32_t) (hdist - 1), 5);
    ofd_bits(o, (uint32_t) (hclen - 4), 4);
    for (int i = 0; i < hclen; i++) ofd_bits(o, clen[order[i]], 3);
    for (int i = 0; i < runs; i++) {
        ofd_bits(o, ccode[rsym[i]], clen[rsym[i]]);
        if (rsym[i] == 16) ofd_bits(o, rextra[i], 2);
        else if (rsym[i] == 17) ofd_bits(o, rextra[i], 3);
        else if (rsym[i] == 18) ofd_bits(o, rextra[i], 7);
    }
    for (int i = 0; i < count; i++) {
        if (dist[i] == 0) {
            ofd_bits(o, lcode[sym[i]], llen[sym[i]]);
            continue;
        }
        int lc = ofd_length_code(sym[i]), dc = ofd_dist_code(dist[i]);
        ofd_bits(o, lcode[257 + lc], llen[257 + lc]);
        if (ofd_lext[lc]) ofd_bits(o, (uint32_t) (sym[i] - ofd_lbase[lc]), ofd_lext[lc]);
        ofd_bits(o, dcode[dc], dlen[dc]);
        if (ofd_dext[dc]) ofd_bits(o, (uint32_t) (dist[i] - ofd_dbase[dc]), ofd_dext[dc]);
    }
    ofd_bits(o, lcode[256], llen[256]);
}

static uint32_t ofd_hash(const uint8_t *p) {
    uint32_t v = ((uint32_t) p[0] << 16) | ((uint32_t) p[1] << 8) | p[2];
    return (v * 2654435761u) >> (32 - OFD_HASH_BITS);
}

/* The longest match for in[pos..] in the chains (which hold positions
 * below pos only), and its distance; 0 if none of 3 or more. */
static size_t ofd_find(const uint8_t *in, size_t len, size_t pos, const int32_t *head, const int32_t *prev,
                       size_t *distOut) {
    if (pos + 3 > len) return 0;
    size_t most = len - pos > OFD_MAX_MATCH ? OFD_MAX_MATCH : len - pos, best = 0;
    int32_t cand = head[ofd_hash(in + pos)];
    int chain = OFD_MAX_CHAIN;
    while (cand >= 0 && (size_t) cand < pos && pos - (size_t) cand <= OFD_WINDOW && chain-- > 0) {
        const uint8_t *a = in + cand, *b = in + pos;
        if (a[best] == b[best]) {
            size_t l = 0;
            while (l < most && a[l] == b[l]) l++;
            if (l > best) {
                best = l;
                *distOut = pos - (size_t) cand;
                if (l == most) break;
            }
        }
        int32_t next = prev[cand & (OFD_WINDOW - 1)];
        if (next >= cand) break;
        cand = next;
    }
    return best >= 3 ? best : 0;
}

/* Puts pos in the chains; returns the next position to insert. */
static size_t ofd_insert(const uint8_t *in, size_t len, size_t pos, int32_t *head, int32_t *prev) {
    if (pos + 3 <= len) {
        uint32_t h = ofd_hash(in + pos);
        prev[pos & (OFD_WINDOW - 1)] = head[h];
        head[h] = (int32_t) pos;
    }
    return pos + 1;
}

uint8_t *of_deflate_zlib(const void *data, size_t len, size_t *out_len) {
    const uint8_t *in = (const uint8_t *) data;
    ofd_out_t o;
    memset(&o, 0, sizeof(o));
    int32_t *head = (int32_t *) malloc(sizeof(int32_t) << OFD_HASH_BITS);
    int32_t *prev = (int32_t *) malloc(sizeof(int32_t) * OFD_WINDOW);
    uint16_t *sym = (uint16_t *) calloc(OFD_BLOCK_SYMS, sizeof(uint16_t));
    uint16_t *dist = (uint16_t *) calloc(OFD_BLOCK_SYMS, sizeof(uint16_t));
    if (head == NULL || prev == NULL || sym == NULL || dist == NULL) {
        o.oom = 1;
        goto done;
    }
    for (int i = 0; i < (1 << OFD_HASH_BITS); i++) head[i] = -1;

    ofd_byte(&o, 0x78); /* deflate, 32 KB window */
    ofd_byte(&o, 0xDA); /* best compression; checksum of the two bytes */

    size_t pos = 0, inserted = 0; /* positions below `inserted` are in the hash chains */
    int count = 0;
    while (pos < len) {
        size_t bestDist = 0;
        size_t best = ofd_find(in, len, pos, head, prev, &bestDist);
        if (inserted <= pos) inserted = ofd_insert(in, len, pos, head, prev);
        /* Lazy matching: a longer match one byte on wins over this one. */
        if (best >= 3 && best < OFD_LAZY_BELOW && pos + 1 < len) {
            size_t nextDist = 0;
            size_t next = ofd_find(in, len, pos + 1, head, prev, &nextDist);
            if (next > best) best = 0;
        }
        if (best >= 3) {
            sym[count] = (uint16_t) best;
            dist[count] = (uint16_t) bestDist;
            for (size_t at = pos + 1; at < pos + best; at++)
                if (inserted <= at) inserted = ofd_insert(in, len, at, head, prev);
            pos += best;
        } else {
            sym[count] = in[pos];
            dist[count] = 0;
            pos++;
        }
        if (++count == OFD_BLOCK_SYMS) {
            ofd_block(&o, sym, dist, count, 0);
            count = 0;
        }
    }
    ofd_block(&o, sym, dist, count, 1);
    if (o.nbits > 0) ofd_byte(&o, (uint8_t) o.bits);

    {
        uint32_t s1 = 1, s2 = 0;
        for (size_t i = 0; i < len; i++) {
            s1 = (s1 + in[i]) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
        uint32_t adler = (s2 << 16) | s1;
        for (int shift = 24; shift >= 0; shift -= 8) ofd_byte(&o, (uint8_t) (adler >> shift));
    }

done:
    free(head);
    free(prev);
    free(sym);
    free(dist);
    if (o.oom) {
        free(o.buf);
        return NULL;
    }
    *out_len = o.len;
    return o.buf;
}

#endif /* OF_DEFLATE_IMPLEMENTED */
#endif /* OF_DEFLATE_IMPLEMENTATION */
