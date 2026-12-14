// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: (c) 2026, ThinkElastic <Think@Elastic.com>

/* Exercise the real stream producer using the target's ring size.
 * cc -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *    -isystem src/firmware/os/hal -Isrc/firmware/os/targets/pocket -Isrc/firmware/api \
 *    tools/tests/test_audio_stream.c -o /tmp/test_audio_stream && \
 *    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 /tmp/test_audio_stream
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "regs.h"
#include "mixer.h"

enum { PAIRS = OF_TARGET_AUDIO_STREAM_SIZE / 4 };
static uint32_t ring[PAIRS], expected[PAIRS];
static _Alignas(4) int16_t pcm[2 * (PAIRS + 8)];
static uint32_t fields[16], mixer_control, read_pos, write_pos;
static unsigned publications, invalidations;

static volatile uint32_t *voice_field(unsigned voice, unsigned field)
{
    assert(voice == 31 && field < 16);
    if (fields[3] & 1u) {
        /* No reprogramming while active. Both spans of each submission must
         * be in memory before the one write to the producer pointer. */
        assert(field == 3 || field == 11);
        if (field == 11) {
            assert(memcmp(ring, expected, sizeof(ring)) == 0);
            ++publications;
        }
    }
    return &fields[field];
}

void of_mixer_vol_target_invalidate(int voice)
{
    assert(voice == 31 && fields[3] == 0);
    ++invalidations;
}

/* Model the separate playback snapshot in the RTL. Writing POS does not
 * refresh this register until playback advances past the hold threshold. */
#undef MIX_CTRL
#undef MIX_VOICE_FIELD
#undef MIX_VOICE_POS
#define MIX_CTRL mixer_control
#define MIX_VOICE_FIELD(v, f) (*voice_field(v, f))
#define MIX_VOICE_POS(v) (assert((v) == 31), read_pos)
#define of_mixer_stream_uncached_base() ((uintptr_t)ring)
#define of_mixer_stream_base() OF_TARGET_SDRAM_BASE
#include "../../src/firmware/os/targets/pocket/audio.c"

static void check_start(uint32_t rate)
{
    assert(of_audio_get_free() == PAIRS - 1 && of_audio_stream_ready());
    assert(fields[0] == OF_TARGET_SDRAM_BASE && fields[1] == PAIRS);
    assert(fields[2] == rate && fields[3] == 15);
    assert(fields[4] == write_pos && fields[11] == write_pos);
    assert(fields[7] == PAIRS && fields[8] == 0);
}

static void submit(const int16_t *src, int count, int accepted)
{
    unsigned before = publications;
    for (int i = 0; i < accepted; ++i) {
        expected[write_pos] = (uint16_t)src[2 * i] |
                              ((uint32_t)(uint16_t)src[2 * i + 1] << 16);
        write_pos = (write_pos + 1) % PAIRS;
    }
    assert(of_audio_stream_write(src, count) == accepted);
    assert(publications == before + (accepted != 0));
    assert(fields[11] == write_pos);
    assert(memcmp(ring, expected, sizeof(ring)) == 0);
}

int main(void)
{
    for (unsigned i = 0; i < sizeof(pcm) / sizeof(*pcm); ++i)
        pcm[i] = (int16_t)(i * 40503u + 0x8000u);
    of_audio_init();
    assert(mixer_control == MIX_CTRL_ENABLE && of_audio_get_free() == PAIRS);
    assert(of_audio_stream_open(-1) == -1 && fields[3] == 0);

    /* POS=1 used to leave no free space following a restart. */
    read_pos = write_pos = 1;
    assert(of_audio_stream_open(22050) == 0);
    check_start(30105u);
    submit(NULL, 8, 0);
    submit(pcm, 0, 0);
    submit(pcm, -1, 0);
    submit(pcm, 2205, 2205); /* 100 ms of native input */
    assert(of_audio_get_free() == PAIRS - 1 - 2205);
    assert(of_audio_stream_open(0) == -1 && fields[11] == write_pos);

    /* Reopen while playing, wrap on either source alignment and ensure a
     * partial write leaves the single reserved pair untouched. */
    for (int shift = 0; shift < 2; ++shift) {
        read_pos = 2 * PAIRS - 3; /* mask the old snapshot to ring capacity */
        write_pos = PAIRS - 3;
        assert(of_audio_stream_open(44100) == 0);
        check_start(60211u);
        submit(pcm + shift, 11, 11);
        submit(pcm + shift, PAIRS, PAIRS - 12);
        assert(of_audio_get_free() == 0 && !of_audio_stream_ready());
        submit(pcm + shift, 1, 0);
        read_pos = 5;
        assert(of_audio_get_free() == 8);
        submit(pcm + shift, 9, 8);
        assert(of_audio_get_free() == 0);
    }

    write_pos = read_pos;
    assert(of_audio_stream_open(192000) == 0);
    check_start(0x20000u);
    of_audio_stream_close();
    assert(fields[3] == 0 && of_audio_get_free() == PAIRS);
    assert(of_audio_write(pcm, 0) == 0 && fields[3] == 0);
    submit(pcm, 8, 8); /* legacy lazy start after close */
    assert(fields[2] == 0x10000u && fields[3] == 15);
    assert(invalidations == 5);
    of_audio_init();
    assert(fields[3] == 0 && of_audio_get_free() == PAIRS);
    printf("PASS audio stream (%u pairs)\n", PAIRS);
    return 0;
}
