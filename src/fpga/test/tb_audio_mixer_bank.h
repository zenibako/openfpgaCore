// SPDX-License-Identifier: Apache-2.0
//
// make audio-mixer-bank runs the same program on the stock mixer, then on
// both Pocket bank entry points. Compare PCM, active voices and end IRQs
// at each output frame, independent of the number of SDRAM stalls or hits.
struct BankTest {
    bool bank;
    FILE *trace;
    unsigned frame = 0;

    struct Slot {
        unsigned base, end, reads, words, fills;
        bool cacheable;
    } slots[32];

    void reset() {
        reset_dut(true);  // program voices between passes, while the queue drains
        for (auto &entry : slots) entry = {};
        auto *tb = dut->rootp->tb_audio_mixer;
        // POS_FRAC has no MMIO write port. RAM survives a soft reset.
        for (int v = 0; v < 32; ++v)
            tb->dut__DOT__vtbl_fsm_mem[(v << 2) | (VTBL_POS_FRAC & 3)] = 0;
        for (unsigned i = 0; i < 1024; ++i)
            tb->sdram_mem[i] = (i + 11) * 0x9e3779b9u;
        dut->sdram_latency = 3;
    }

    void voice(unsigned v, unsigned base, unsigned length, unsigned rate,
               unsigned ctrl, unsigned start = 0, unsigned gain = 0x3040) {
        slots[v] = {base, base + length * (ctrl & CTRL_STEREO ? 4u : 2u),
                    0, 0, 0, bank && (ctrl & CTRL_BANK) && !(ctrl & CTRL_STREAM)
                                  && !(base & 3)};
        mmio_voice_write(v, VTBL_ADDR, base);
        mmio_voice_write(v, VTBL_LEN, length);
        mmio_voice_write(v, VTBL_RATE, rate);
        mmio_voice_write(v, VTBL_POS_INT, start);
        mmio_voice_write(v, VTBL_LOOP_START, 0);
        mmio_voice_write(v, VTBL_LOOP_END, length);
        mmio_voice_write(v, VTBL_VOL_RATE, 0);
        mmio_voice_write(v, VTBL_VOL_TARGET, gain);
        mmio_voice_write(v, VTBL_VOL_LR, gain);
        mmio_voice_write(v, VTBL_CTRL, ctrl | CTRL_ACTIVE);
    }

    void observe_request() {
        const unsigned v = dut->read_voice;
        const unsigned addr = dut->read_address;
        const unsigned words = 1 + dut->read_length;
        Slot &s = slots[v];
        // Ordinary mono taps can share a word with padding at either end.
        // Prefetch must stay strictly inside the sample allocation.
        const bool valid = words == 8
            ? s.cacheable && !(addr & 31) && addr >= s.base && addr + 32 <= s.end
            : words <= 2 && !(addr & 3) && addr >= (s.base & ~3u)
                         && addr + words * 4 <= ((s.end + 3) & ~3u);
        if (!valid) {
            printf("  FAIL frame %u voice %u read %u words at %x, sample [%x,%x) cacheable=%u\n",
                   frame, v, words, addr, s.base, s.end, s.cacheable);
            std::exit(1);
        }
        ++s.reads;
        s.words += words;
        s.fills += words == 8;
    }

    void play(unsigned count) {
        dut->hold_mixer = 0;
        while (count--) {
            unsigned cycles = 0;
            do {
                if (++cycles > 10000) {
                    printf("  FAIL frame %u timeout at mixer state %u\n", frame, dut->mixer_state);
                    std::exit(1);
                }
                if (dut->read_issued) observe_request();
                // Add gaps between beats as well as first-beat latency.
                dut->stall_sdram = (cycles + frame) % 5 < 2;
                tick();
            } while (!dut->sample_wr);
            const unsigned pcm = dut->sample_data, active = dut->voice_active_mask;
            const unsigned irq = dut->voice_end_pending;
            if (bank) {
                unsigned p = 0, a = 0, i = 0;
                if (std::fscanf(trace, "%x %x %x", &p, &a, &i) != 3 ||
                    pcm != p || active != a || irq != i) {
                    printf("  FAIL frame %u PCM/active/IRQ %08x %08x %08x, stock %08x %08x %08x\n",
                           frame, pcm, active, irq, p, a, i);
                    std::exit(1);
                }
            } else {
                std::fprintf(trace, "%08x %08x %08x\n", pcm, active, irq);
            }
            ++frame;
        }
        dut->hold_mixer = 1;
        dut->stall_sdram = 0;
    }
};

static void test_audio_bank(bool bank, const char *path) {
    printf("test_audio_bank (%s):\n", bank ? "bank" : "stock");
    BankTest t{bank, std::fopen(path, bank ? "r" : "w")};
    if (!t.trace) { std::perror(path); std::exit(1); }
    constexpr unsigned loop = CTRL_LOOP | CTRL_BANK;
    constexpr unsigned stereo = loop | CTRL_STEREO;

    // 20 independent 22.05 kHz mono sources. Odd lengths and non-line-aligned
    // bases make overfetch at both ends visible on every wrap.
    t.reset();
    for (unsigned v = 0; v < 20; ++v)
        t.voice(v, 4 + 200 * v, 95, 0x759a, loop);
    t.play(512);
    unsigned reads = 0, words = 0;
    for (const auto &s : t.slots) {
        reads += s.reads;
        words += s.words;
    }
    printf("  20 voices / 512 frames: %u SDRAM requests, %u words\n", reads, words);
    if (bank) {
        unsigned stock_reads = 0, stock_words = 0;
        check(std::fscanf(t.trace, "%u %u", &stock_reads, &stock_words) == 2 &&
              reads * 2 < stock_reads && words < stock_words,
              "20 voices cut request count by more than half and reduce transferred words");
    } else {
        std::fprintf(t.trace, "%u %u\n", reads, words);
    }

    // Fractional seam inside an allocation, stereo crossings and two endings,
    // including one fully muted voice that still needs to retire on time.
    t.reset();
    t.voice(0, 20, 101, 0x08000, loop);
    mmio_voice_write(0, VTBL_LOOP_START, 19);
    mmio_voice_write(0, VTBL_LOOP_END, 78);
    t.voice(31, 532, 73, 0x1a327, stereo);
    t.voice(19, 900, 91, 0x12567, CTRL_BANK | CTRL_STEREO);
    t.voice(5, 1296, 69, 0x08000, CTRL_BANK, 0, 0);
    t.play(360);
    check_eq_u32("audible and muted one-shot IRQs", dut->voice_end_pending, (1u << 19) | (1u << 5));
    if (bank) {
        check(t.slots[0].fills && t.slots[31].fills, "mono and stereo voices both use line fills");
        check(!t.slots[5].reads, "muted voice retires without sample reads");
    }

    // The same mono PCM packed at a halfword offset. Use aligned stock PCM as
    // oracle since the legacy tap selector assumes even halfwords at the base.
    t.reset();
    if (bank) {
        auto &mem = dut->rootp->tb_audio_mixer->sdram_mem;
        for (int i = 45; i > 0; --i) mem[i] = (mem[i] << 16) | (mem[i-1] >> 16);
        mem[0] <<= 16;
    }
    t.voice(7, bank ? 2 : 0, 89, 0x08000, loop);
    t.play(200);

    // Unmarked PCM and a stream with CTRL[4] set must always bypass. At an
    // integer position each stereo voice needs just one word, even on wrap.
    t.reset();
    t.voice(1, 0, 64, 0x10000, CTRL_LOOP | CTRL_STEREO);
    t.voice(13, 1024, 512, 0x10000, stereo | CTRL_STREAM, 32);
    mmio_voice_write(13, VTBL_WPTR, 448);
    t.play(128);
    if (bank)
        check(t.slots[1].words == 128 && t.slots[13].words == 128,
              "integer stereo skips tap 1 for plain and stream voices");

    // Same-address replacement must force a new read while another hot slot
    // continues hitting. Change the exact word at the held playback position.
    t.reset();
    t.voice(0, 0, 96, 0, loop, 32);
    t.voice(31, 512, 96, 0, loop, 32);
    t.play(3);
    for (int field : {VTBL_ADDR, VTBL_CTRL, VTBL_POS_INT}) {
        dut->rootp->tb_audio_mixer->sdram_mem[16] ^= 0x8000;
        if (field == VTBL_ADDR) mmio_voice_write(0, VTBL_ADDR, 0);
        if (field == VTBL_POS_INT) mmio_voice_write(0, VTBL_POS_INT, 32);
        if (field != VTBL_ADDR) mmio_voice_write(0, VTBL_CTRL, loop | CTRL_ACTIVE);
        t.play(3);
    }
    if (bank)
        check(t.slots[0].fills == 4 && t.slots[31].fills == 1,
              "ADDR, CTRL and retrigger invalidate only the selected voice");

    // Stop and reuse a slot while its AR is blocked, then partway through
    // the data burst. The SDRAM stub has already captured the old first word
    // in the second case, so publishing the canceled fill would replay it.
    for (bool before_accept : {true, false}) {
        t.reset();
        t.voice(0, 0, 96, 0, loop, 32);
        dut->sdram_latency = 0;
        dut->stall_address = 1;
        dut->stall_sdram = 1;
        dut->hold_mixer = 0;
        int timeout = 0;
        while (!dut->read_valid && timeout++ < 1000) tick();
        const unsigned addr = dut->read_address, len = dut->read_length;
        auto accept = [&]() {
            check(dut->read_valid && !dut->read_pending && dut->read_address == addr &&
                  dut->read_length == len, "address and burst length remain stable until accepted");
            dut->stall_address = 0;
            t.observe_request();
            tick();
        };
        if (!before_accept) {
            accept();
            if (bank) {
                dut->stall_sdram = 0;
                tick(3);
                dut->stall_sdram = 1;
            }
        }
        mmio_voice_write(0, VTBL_CTRL, 0);
        dut->rootp->tb_audio_mixer->sdram_mem[16] ^= 0x8000;
        mmio_voice_write(0, VTBL_POS_INT, 32);
        mmio_voice_write(0, VTBL_CTRL, loop | CTRL_ACTIVE);
        if (before_accept) accept();
        check(dut->read_pending, "canceled read still outstanding");
        t.play(3);
        if (bank)
            check(t.slots[0].fills == 2 && t.slots[0].reads == 2 && !dut->read_pending,
                  "canceled burst drains without publishing a stale line");
    }

    // Requested sample is word 4 inside the line. A failed fill must drain,
    // retry at the original tap address, and leave the tag invalid.
    t.reset();
    t.voice(0, 0, 96, 0, loop, 40);
    dut->fail_fill = bank;
    t.play(1);
    dut->fail_fill = 0;
    if (bank)
        check(t.slots[0].fills == 1 && t.slots[0].reads == 2,
              "corrupt line retries the tap directly");
    t.play(2);
    if (bank)
        check(t.slots[0].fills == 2 && t.slots[0].reads == 3,
              "failed line is refilled once before subsequent hits");

    if (std::fclose(t.trace) != 0) { std::perror(path); std::exit(1); }
    printf("  %u PCM, active mask and IRQ frames %s\n", t.frame, bank ? "matched stock" : "recorded");
}
