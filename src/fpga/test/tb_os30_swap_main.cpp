// SPDX-License-Identifier: Apache-2.0
#include "Vtb_os30_swap.h"
#include <algorithm>
#include <cassert>
#include <cstdio>

static Vtb_os30_swap dut;
static void cpu_tick() {
    dut.clk = 1;
    dut.eval();
    dut.clk = 0;
    dut.eval();
}

// Issue CMD_FLIP at a chosen CPU tick relative to the first fetch scanline.
// Check each burst in the first two rows, then consume any deferred flip.
static void trial(int width, int height, int phase, int tick, bool change_mode) {
    dut.rst_n = dut.vid = dut.swap = dut.init_aw = dut.init_w = 0;
    dut.height = height;
    dut.width = width;
    dut.x_count = 779;
    dut.y_count = 524;
    dut.vsync = dut.line_start = 0;
    for (int i = 0; i < 12; ++i) {
        dut.vid = !dut.vid;
        cpu_tick();
    }
    // Initialize the displayed buffer through the normal MMIO write port.
    dut.rst_n = dut.init_aw = dut.init_w = 1;
    for (int i = 0; i < 32; ++i) {
        dut.eval();
        bool aw = dut.awready, w = dut.wready;
        cpu_tick();
        if (aw) dut.init_aw = 0;
        if (w) dut.init_w = 0;
    }
    assert(!dut.init_aw && !dut.init_w && dut.base == 0 && !dut.pending);

    const int fetch_line = 17 + std::max(0, 240 - height) / 2;
    const int row_words = width / (dut.indexed ? 4 : 2);
    int rel = -1000000, seen = 0, sent = 0;
    unsigned first_base = 0;
    for (int i = 0; i < 150000 && seen < 2 * row_words; ++i) {
        // 24.576 MHz raster, 95 MHz CPU. line_start and VS are registered.
        phase += 24576;
        if (phase >= 95000) {
            phase -= 95000;
            dut.vid = 1;
            dut.eval();
            dut.line_start = (dut.x_count == 0);
            dut.vsync = (dut.x_count == 0 && dut.y_count == 0);
            if (++dut.x_count == 780) {
                dut.x_count = 0;
                dut.y_count = (dut.y_count + 1) % 525;
                if (dut.y_count == fetch_line - 1)
                    rel = -((780 * 95000 - phase + 24575) / 24576);
                if (dut.y_count == fetch_line) assert(rel == 0);
            }
            dut.vid = 0;
            dut.eval();
        }
        // A new request to center 200 lines must not reopen this frame.
        if (change_mode && rel == 80) dut.height = 200;
        dut.swap = (rel++ == tick);
        sent += dut.swap;
        cpu_tick();
        if (dut.rd) {
            assert(dut.len == std::min(40, row_words - seen % row_words));
            if (!seen) first_base = dut.addr;
            assert(dut.addr == first_base + 2 * seen);
            seen += dut.len;
        }
    }
    assert(seen == 2 * row_words && sent == 1);
    assert(first_base == dut.base && dut.pending == (dut.base == 0));
    if (tick <= -8) assert(dut.base == 0x80000);
    if (tick >= 12) assert(dut.base == 0);

    // Skip idle lines and present the next VS pulse.
    dut.vsync = dut.line_start = dut.swap = 0;
    for (int i = 0; i < 70; ++i) cpu_tick();
    dut.y_count = 0;
    dut.vsync = 1;
    for (int i = 0; i < 4; ++i) cpu_tick();
    dut.vsync = 0;
    for (int i = 0; i < 12; ++i) cpu_tick();
    assert(dut.base == 0x80000 && !dut.pending);
}

static int run_modes(bool indexed) {
    dut.indexed = indexed;
    const int modes[][2] = {{320,240}, {320,200}, {320,224}, {320,256},
                            {320,288}, {400,300}, {256,240}, {640,480}};
    int cases = 0;
    for (const auto &mode : modes) {
        for (int phase : {0,23000,47000,93000}) {
            for (int tick : {-300,-8,-4,-3,-2,-1,0,1,2,3,4,5,6,7,8,9,10,11,12,
                             400,1500,3000,3014,3016,3018,3020,3030}) {
                trial(mode[0], mode[1], phase, tick, false);
                ++cases;
            }
            if (mode[1] == 240 || mode[1] == 224) {
                for (int tick : {100,400,1500,3000}) {
                    trial(mode[0], mode[1], phase, tick, true);
                    ++cases;
                }
            }
        }
    }
    return cases;
}

int main(int argc, char **argv) {
    Verilated::commandArgs(argc, argv);
    int direct = run_modes(false);
    if (dut.has_analog) {
        int indexed = run_modes(true);
        std::printf("PASS: %d indexed and %d RGB565 flip and mode-change cases\n", indexed, direct);
    } else {
        std::printf("PASS: %d os30 flip and mode-change cases\n", direct);
    }
    dut.final();
}
