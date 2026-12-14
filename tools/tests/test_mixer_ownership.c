/* Interrupt interleavings and delayed hardware acknowledgement in the real HAL. */
#define _DEFAULT_SOURCE
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include "bank_preload.h"
#include "of_smp_bank.h"
#include MIXER_SOURCE

static uint32_t registers[0x900 / 4], pending_ends, clear_bits;
static unsigned group_writes[2], flushes;
static const void *last_flush;
static uint32_t last_flush_bytes;
static unsigned irq_enabled = 8, boundary_count, inject_at;
static int interrupt_pending, flush_interrupt, in_interrupt;
static int check_stopped_writes;
static of_mixer_handle_t interrupt_handle;
static const uint8_t *const cached_pcm = (void *)(uintptr_t)(OF_TARGET_SDRAM_BASE + 0x100000);
static const uint8_t *const music_pcm = (void *)(uintptr_t)(OF_TARGET_SDRAM_UNCACHED_BASE + 0x200000);

/* Exercise the actual preload, validation, LPF and publication with one
 * 32 KiB sample between metadata and an untrusted trailer. */
enum { BLOB_OFFSET = 4096, BLOB_BYTES = 32768, BANK_BYTES = BLOB_OFFSET + BLOB_BYTES + 128 };
static uint8_t *bank;
static int malformed_bank, bank_published;

int file_slot_get_count(void) { return 1; }
const char *file_slot_get(int idx, uint32_t *slot)
{
    assert(idx == 0);
    *slot = 7;
    return "test.ofsf";
}
long of_file_size(uint32_t slot) { assert(slot == 7); return BANK_BYTES; }
int of_file_read_chunked(uint32_t slot, uint32_t offset, void *dest, uint32_t total)
{
    assert(slot == 7 && !offset && dest == bank && total == BANK_BYTES);
    assert(last_flush == bank && last_flush_bytes == 64 && *(uint32_t *)bank == 0);
    memset(bank, 0, total);
    ofsf_header_t *hdr = dest;
    hdr->magic = OFSF_MAGIC;
    hdr->version = OFSF_VERSION;
    hdr->zone_count = 1;
    hdr->sample_rate = 22050;
    hdr->sample_data_offset = BLOB_OFFSET;
    hdr->sample_data_size = BLOB_BYTES;
    ofsf_preset_t *presets = (ofsf_preset_t *)(hdr + 1);
    presets[0].zone_count = 1;
    ofsf_zone_t *zone = (ofsf_zone_t *)(presets + OFSF_PRESET_COUNT);
    zone->sample_length = BLOB_BYTES / 2 + malformed_bank;
    *(int16_t *)(bank + BLOB_OFFSET) = 1000;
    return 0;
}
void of_term_puts(const char *s) { (void)s; }
void of_cache_invalidate_icache(void) {}
void services_table_set_smp_bank(const void *base, uint32_t size)
{
    assert(!bank_published && base == bank && size == BANK_BYTES);
    assert(last_flush == bank && last_flush_bytes == BANK_BYTES);
    bank_published = 1;
}

static void settle_clear(void)
{
    pending_ends &= ~clear_bits;
    clear_bits = 0;
}

static void deliver_interrupt(void)
{
    if (!irq_enabled || !interrupt_pending || in_interrupt) return;
    interrupt_pending = 0;
    in_interrupt = 1;
    unsigned saved = irq_enabled;
    irq_enabled = 0;
    interrupt_handle = of_mixer_alloc_for_group_h(OF_MIXER_GROUP_MUSIC, music_pcm, 64, 22050, 1, 100);
    assert(!irq_enabled); /* HAL calls must preserve disabled entry state. */
    irq_enabled = saved;
    in_interrupt = 0;
}

static void boundary(void)
{
    settle_clear();
    if (in_interrupt) return;
    if (++boundary_count == inject_at) interrupt_pending = 1;
    deliver_interrupt();
}

static uint32_t test_irq_save(void)
{
    boundary();
    uint32_t saved = irq_enabled;
    irq_enabled = 0;
    return saved;
}

static void test_irq_restore(uint32_t prev)
{
    if (prev) irq_enabled = 8;
    boundary();
}

static volatile uint32_t *test_reg(unsigned offset)
{
    assert(offset < sizeof(registers) && !(offset & 3));
    boundary();
    if (offset == 0x814 || offset == 0x818) {
        assert(!irq_enabled);
        group_writes[(offset - 0x814) / 4]++;
    }
    if (check_stopped_writes && offset < 0x800 && (offset & 63) < 8)
        assert(!(registers[((offset & ~63u) + 12) / 4] & 1));
    return &registers[offset / 4];
}

static volatile uint32_t *test_pending(void) { boundary(); return &pending_ends; }
static volatile uint32_t *test_clear(void) { boundary(); return &clear_bits; }

void of_cache_flush_range(void *ptr, uint32_t bytes)
{
    if (ptr == cached_pcm) {
        assert(bytes == 128);
    } else {
        assert(bank && (uintptr_t)ptr >= (uintptr_t)bank);
        assert((uintptr_t)ptr + bytes <= (uintptr_t)bank + BANK_BYTES);
        if (bytes == BANK_BYTES && !malformed_bank)
            assert(*(int16_t *)(bank + BLOB_OFFSET) == 292); /* Filtered before writeback. */
    }
    last_flush = ptr;
    last_flush_bytes = bytes;
    flushes++;
    if (flush_interrupt) {
        /* A main-thread sample flush must not mask timer ticks. */
        assert(irq_enabled);
        flush_interrupt = 0;
        interrupt_pending = 1;
    }
    boundary();
}

static void reset(void)
{
    inject_at = boundary_count = 0;
    interrupt_pending = flush_interrupt = in_interrupt = 0;
    check_stopped_writes = 0;
    interrupt_handle = 0;
    irq_enabled = 8;
    memset(registers, 0, sizeof(registers));
    pending_ends = clear_bits = 0;
    of_mixer_init(32, 48000);
    settle_clear();
    boundary_count = 0;
    group_writes[0] = group_writes[1] = flushes = 0;
}

static of_mixer_handle_t play(int group, int priority)
{
    return of_mixer_alloc_for_group_h(group, music_pcm, 64, 22050, priority, 100);
}

static void assert_groups(void)
{
    for (int i = 0; i < 32; ++i) {
        uint32_t packed = registers[(i < 16 ? 0x814 : 0x818) / 4];
        assert(((packed >> (2 * (i & 15))) & 3) == group_shadow[i]);
    }
}

static const uint8_t *load_bank(int malformed)
{
    malformed_bank = malformed;
    uintptr_t base = (of_mixer_stream_base() - BANK_BYTES) & ~(OF_TARGET_AUDIO_RESERVE_ALIGN - 1u);
    /* Use a hint, never replace an existing mapping. */
    bank = mmap((void *)base, BANK_BYTES, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert((uintptr_t)bank == base);
    assert(bank_preload() == (malformed ? -5 : 0));
    assert(bank_published == !malformed && flushes == 2);
    if (!malformed) assert(bank_preload() == 0 && flushes == 2);
    return bank + BLOB_OFFSET;
}

static void check_play(const uint8_t *pcm, uint32_t count, int flush, unsigned ctrl)
{
    unsigned before = flushes;
    of_mixer_handle_t h = of_mixer_play_h(pcm, count, 22050, 1, 100);
    assert(h && MIX_VOICE_CTRL(h & 255) == ctrl);
    assert(flushes == before + flush);
    if (flush) assert(last_flush == pcm && last_flush_bytes == count * 2);
    of_mixer_stop_h(h);
}

static void test_bank(void)
{
    const uint8_t *pcm = load_bank(0);
    of_mixer_init(32, 48000); /* An app may reinitialize after the preload. */
    group_writes[0] = group_writes[1] = 0;
    unsigned before = flushes;
    for (int i = 0; i < 100; ++i) {
        of_mixer_handle_t h = of_mixer_alloc_for_group_h(OF_MIXER_GROUP_MUSIC,
                                      pcm, BLOB_BYTES / 2, 22050, 1, 100);
        assert(h && MIX_VOICE_CTRL(h & 255) == 0x11);
        of_mixer_stop_h(h);
    }
    assert(flushes == before && group_writes[0] == 1 && !group_writes[1]);
    printf("100 bank notes, %u per-note flushes, %u group write\n",
           flushes - before, group_writes[0] + group_writes[1]);
    of_mixer_handle_t h = of_mixer_play_h(pcm, 64, 22050, 1, 100);
    unsigned voice = h & 255;
    assert(h && MIX_VOICE_CTRL(voice) == 0x11);
    of_mixer_set_loop_h(h, 8, 60);
    assert(MIX_VOICE_CTRL(voice) == 0x15);
    of_mixer_set_loop(voice, -1, 0);
    assert(MIX_VOICE_CTRL(voice) == 0x11);
    h = of_mixer_retrigger_h(h, cached_pcm, 64, 48000, 100);
    assert(h && MIX_VOICE_CTRL(voice) == 1 && flushes == before + 1);
    h = of_mixer_retrigger_h(h, pcm + 4, 64, 48000, 100);
    assert(h && MIX_VOICE_CTRL(voice) == 0x11 && flushes == before + 1);
    of_mixer_stop_h(h);
    check_play(pcm + 2, 64, 0, 1); /* Halfword aligned, word cache disabled. */
    check_play(pcm + BLOB_BYTES - 128, 64, 0, 0x11);
    check_play(pcm - 4, 64, 1, 1);
    check_play(pcm + BLOB_BYTES - 128, 65, 1, 1);
    check_play(bank, 64, 1, 1);
    check_play(music_pcm, 64, 0, 1);
    uintptr_t alias = (uintptr_t)pcm - OF_TARGET_SDRAM_BASE + OF_TARGET_SDRAM_UNCACHED_BASE;
    check_play((const uint8_t *)alias, 64, 0, 0x11);
    of_mixer_set_bank_samples(NULL, 0); /* App relaunch drops trust. */
    check_play(pcm, 64, 1, 1);
    of_mixer_set_bank_samples(cached_pcm, 128); /* Outside reservation. */
    check_play(cached_pcm, 64, 1, 1);
    of_mixer_set_bank_samples(pcm, UINT32_MAX - 1);
    check_play(pcm, 64, 1, 1);
    assert(munmap(bank, BANK_BYTES) == 0);
}

static void test_immutable_effects(void)
{
    uint8_t *owned = mmap((void *)cached_pcm, 4096, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(owned == cached_pcm);
    memset(owned, 23, 128);
    flush_interrupt = 1;
    const uint8_t *alias = of_mixer_publish_immutable_pcm(owned, 64);
    assert((uintptr_t)alias == OF_TARGET_SDRAM_UNCACHED_BASE + 0x100000);
    assert(flushes == 1 && interrupt_handle);
    assert(of_mixer_publish_immutable_pcm(alias, 64) == alias);
    assert(of_mixer_publish_immutable_pcm(owned, UINT32_MAX) == owned);
    assert(of_mixer_publish_immutable_pcm(owned, 0) == owned);
    assert(!of_mixer_publish_immutable_pcm(NULL, 64));
    assert(!of_mixer_alloc_immutable_for_group_h(0, alias, UINT32_MAX, 48000, 1, 100));
    assert(!of_mixer_alloc_immutable_for_group_h(0, NULL, 64, 48000, 1, 100));

    /* Half-Life starts AUX paused, then updates its playback parameters.
     * Doom, Duke and Diablo use SFX. Neither group implies immutability. */
    for (int i = 0; i < 100; ++i) {
        int group = i & 1 ? OF_MIXER_GROUP_AUX : OF_MIXER_GROUP_SFX;
        of_mixer_handle_t h = of_mixer_alloc_immutable_for_group_h(
            group, alias, 64, i & 1 ? 0 : 22050, 1, 100);
        unsigned voice = h & 255;
        assert(h && voice == 30 && of_mixer_handle_group(h) == group);
        assert(MIX_VOICE_ADDR(voice) == (uintptr_t)owned);
        assert(MIX_VOICE_CTRL(voice) == 0x11);
        of_mixer_set_loop_h(h, 8, 60);
        assert(MIX_VOICE_CTRL(voice) == 0x15);
        h = of_mixer_retrigger_h(h, alias, 64, 22050, 100);
        assert(h && MIX_VOICE_CTRL(voice) == 1);
        of_mixer_stop_h(h);
        assert(!MIX_VOICE_CTRL(voice));
    }
    assert(flushes == 1);
    printf("100 immutable effects from one load-time flush\n");

    /* Rewriting the same allocation before a new publication requires a
     * new flush. Neither the address nor group transfers the old grant. */
    memset(owned, 42, 128);
    assert(of_mixer_publish_immutable_pcm(owned, 64) == alias && flushes == 2);
    of_mixer_handle_t h = of_mixer_alloc_for_group_h(0, alias, 64, 22050, 1, 100);
    assert(h && MIX_VOICE_CTRL(h & 255) == 1);
    of_mixer_stop_h(h);
    h = of_mixer_alloc_immutable_for_group_h(0, owned, 64, 22050, 1, 100);
    assert(h && MIX_VOICE_CTRL(h & 255) == 0x11 && flushes == 3);
    of_mixer_stop_h(h);
    assert(munmap(owned, 4096) == 0);

    /* Even an explicit opt-in cannot cache a halfword start, the stream
     * ring, or a sample crossing into a reserved audio allocation. */
    uintptr_t ring = audio_stream_base - OF_TARGET_SDRAM_BASE + OF_TARGET_SDRAM_UNCACHED_BASE;
    const uint8_t *reserved = (const uint8_t *)(uintptr_t)audio_stream_base;
    assert(of_mixer_publish_immutable_pcm(reserved, 64) == reserved);
    const uint8_t *uncacheable[] = { alias + 2, (const uint8_t *)ring,
                                     (const uint8_t *)(ring - 4) };
    for (unsigned i = 0; i < sizeof uncacheable / sizeof *uncacheable; i++) {
        h = of_mixer_alloc_immutable_for_group_h(0, uncacheable[i], 64, 22050, 1, 100);
        assert(h && MIX_VOICE_CTRL(h & 255) == 1);
        of_mixer_stop_h(h);
    }
    assert(flushes == 3 && of_mixer_handle_active(interrupt_handle));
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    reset();
    if (!strcmp(argv[1], "alloc")) {
        flush_interrupt = 1;
        of_mixer_handle_t main_handle = of_mixer_play_h(cached_pcm, 64, 48000, 100, 200);
        assert(main_handle && interrupt_handle);
        assert(of_mixer_handle_active(main_handle));
        assert(of_mixer_handle_active(interrupt_handle));
        assert((main_handle & 255) != (interrupt_handle & 255));
        assert_groups();
    } else if (!strcmp(argv[1], "grouped")) {
        of_mixer_handle_t occupied[31];
        for (int i = 0; i < 31; ++i) occupied[i] = play(OF_MIXER_GROUP_SFX, 100);
        of_mixer_stop_h(occupied[15]);
        registers[0x830 / 4] = active_shadow;
        flush_interrupt = 1;
        of_mixer_handle_t h = of_mixer_alloc_for_group_h(0, cached_pcm, 64, 48000, 100, 200);
        assert(h && of_mixer_handle_active(h));
        /* A higher-priority SFX may legitimately steal the newly allocated note. */
        for (int i = 0; i < 31; ++i)
            if (i != 15) assert(of_mixer_handle_active(occupied[i]));
        assert_groups();
    } else if (!strcmp(argv[1], "lag")) {
        of_mixer_handle_t handles[31];
        for (int i = 0; i < 31; ++i) handles[i] = play(1, 1);
        assert(registers[0x830 / 4] == 0); /* HW has not consumed the starts. */
        assert(play(1, 1) == OF_MIXER_HANDLE_INVALID);
        for (int i = 0; i < 31; ++i) assert(of_mixer_handle_active(handles[i]));
        assert(!(active_shadow & (1u << 31)));
    } else if (!strcmp(argv[1], "groups")) {
        of_mixer_handle_t h = play(1, 1);
        of_mixer_stop_h(h);
        assert(of_mixer_play_h(music_pcm, 64, 48000, 100, 200));
        assert_groups();
    } else if (!strcmp(argv[1], "group-writes")) {
        for (int i = 0; i < 32; ++i) {
            of_mixer_set_group(i, (i % 3) + 1);
            of_mixer_set_group(i, (i % 3) + 1);
            assert_groups();
            assert(group_writes[0] == (unsigned)(i < 16 ? i + 1 : 16));
            assert(group_writes[1] == (unsigned)(i < 16 ? 0 : i - 15));
        }
        of_mixer_init(32, 48000);
        of_mixer_set_group(16, 3);
        assert_groups();
    } else if (!strcmp(argv[1], "immutable")) {
        test_immutable_effects();
    } else if (!strcmp(argv[1], "bank")) {
        test_bank();
    } else if (!strcmp(argv[1], "bank-invalid")) {
        const uint8_t *pcm = load_bank(1);
        check_play(pcm, 64, 1, 1);
        assert(munmap(bank, BANK_BYTES) == 0);
    } else if (!strcmp(argv[1], "loop-stolen")) {
        const uint8_t *pcm = load_bank(0);
        of_mixer_handle_t old = of_mixer_alloc_for_group_h(1, pcm, 64, 22050, 0, 100);
        assert(old && MIX_VOICE_CTRL(old & 255) == 0x11);
        for (int i = 1; i < 31; ++i) assert(play(1, 1));
        inject_at = boundary_count + 2; /* Timer wants the slot during LOOP update. */
        of_mixer_set_loop(old & 255, 4, 60);
        assert(interrupt_handle && (interrupt_handle & 255) == (old & 255));
        assert(MIX_VOICE_CTRL(old & 255) == 1);
        assert(munmap(bank, BANK_BYTES) == 0);
    } else if (!strcmp(argv[1], "retrigger")) {
        of_mixer_handle_t old = play(1, 1);
        flush_interrupt = 1;
        of_mixer_handle_t h = of_mixer_retrigger_h(old, cached_pcm, 64, 48000, 200);
        assert(h && h != old && of_mixer_handle_active(h));
        assert(!of_mixer_handle_active(old));
        assert(of_mixer_handle_active(interrupt_handle));
        assert((h & 255) != (interrupt_handle & 255));
    } else if (!strcmp(argv[1], "retrigger-stolen")) {
        of_mixer_handle_t old = play(1, 0);
        for (int i = 1; i < 31; ++i) assert(play(1, 1));
        registers[0x830 / 4] = active_shadow;
        flush_interrupt = 1;
        assert(!of_mixer_retrigger_h(old, cached_pcm, 64, 48000, 200));
        assert(of_mixer_handle_active(interrupt_handle));
        unsigned voice = interrupt_handle & 255;
        assert(registers[(voice * 64) / 4] == OF_TARGET_SDRAM_BASE + 0x200000);
    } else if (!strcmp(argv[1], "invalid")) {
        of_mixer_handle_t old = play(1, 1);
        assert(!of_mixer_retrigger_h(old, NULL, 64, 48000, 200));
        assert(of_mixer_handle_active(old));
        assert(!of_mixer_alloc_for_group_h(3, (void *)1, 64, 48000, 100, 200));
        assert(!of_mixer_alloc_for_group_h(3, music_pcm, UINT32_MAX, 48000, 100, 200));
        assert(group_shadow[30] == 0);
        assert_groups();
    } else if (!strcmp(argv[1], "ended")) {
        of_mixer_handle_t old = play(1, 1), ended[2];
        pending_ends = 1u << (old & 255);
        of_mixer_handle_t h = of_mixer_retrigger_h(old, music_pcm, 64, 48000, 100);
        assert(h && of_mixer_handle_active(h));
        assert(of_mixer_poll_ended_h(ended, 2) == 0);
        pending_ends = 1u << (h & 255);
        assert(of_mixer_poll_ended_h(ended, 2) == 1 && ended[0] == h);
        assert(!of_mixer_handle_active(h));
        of_mixer_handle_t next = play(1, 1);
        of_mixer_stop_h(h);
        assert(of_mixer_handle_active(next));
    } else if (!strcmp(argv[1], "play-stop")) {
        for (int i = 0; i < 31; ++i) assert(play(1, 1));
        check_stopped_writes = 1;
        assert(play(0, 100));
    } else if (!strcmp(argv[1], "retrigger-stop")) {
        of_mixer_handle_t h = play(1, 1);
        check_stopped_writes = 1;
        assert(of_mixer_retrigger_h(h, music_pcm, 64, 48000, 100));
    } else if (!strcmp(argv[1], "boundaries")) {
        for (int mode = 0; mode < 5; ++mode) {
            for (unsigned event = 1; event <= 60; ++event) {
                reset();
                of_mixer_handle_t old = mode == 3 ? play(1, 1) : 0;
                boundary_count = 0;
                inject_at = event;
                of_mixer_handle_t h = 0;
                if (mode == 0) h = of_mixer_play_h(cached_pcm, 64, 48000, 100, 200);
                if (mode == 1) h = of_mixer_alloc_for_group_h(0, cached_pcm, 64, 48000, 100, 200);
                if (mode == 2) of_mixer_set_group(30, 3);
                if (mode == 3) h = of_mixer_retrigger_h(old, cached_pcm, 64, 48000, 200);
                if (mode == 4) h = of_mixer_alloc_immutable_for_group_h(0, cached_pcm, 64, 48000, 100, 200);
                inject_at = 0;
                if (mode != 2) assert(h && of_mixer_handle_active(h));
                if (interrupt_handle) {
                    assert(of_mixer_handle_active(interrupt_handle));
                    if (h) assert((h & 255) != (interrupt_handle & 255));
                }
                assert(irq_enabled == 8);
                assert_groups();
            }
        }
    } else assert(0);
    puts("PASS");
    return 0;
}
