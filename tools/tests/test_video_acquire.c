/* Drive the real of_video_acquire_next against a modelled GPU flip, display
 * swap slot and vsync IRQ (gpu_core / axi_periph_slave semantics): a slow
 * GPU, back-to-back flips, a paused system menu, a wedged flip and delayed
 * presentation IRQs.  check_video_acquire.py substitutes the RV32 asm. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>

#define read_cycles regs_read_cycles     /* its body reads real MMIO */
#include "regs.h"
#undef read_cycles

/* Capture the addresses that need behaviour, then route every access. */
#undef REG32
#define REG32(addr) ((uintptr_t)(addr))
static const uintptr_t SWAP_CTRL_ADDR = FB_SWAP_CTRL;
static const uintptr_t FENCE_ADDR = GPU_FENCE_REACHED_REG;
static const uintptr_t VSYNC_PENDING_ADDR = VSYNC_IRQ_PENDING;
static const uintptr_t MODE_SIZE_ADDR = FB_MODE_SIZE;
#undef REG32
static volatile uint32_t *mock_reg(uintptr_t addr);
#define REG32(addr) (*mock_reg((uintptr_t)(addr)))

/* 100 MHz CPU, 60 Hz vblanks, 10 cycles per register access. */
#define VBLANK_CYCLES 1666667ull
#define ACCESS_CYCLES 10ull
#define MS(n) ((uint64_t)(n) * 100000ull)
uint32_t g_cpu_freq_hz = 100000000u;
static uint64_t now, next_vblank = VBLANK_CYCLES;
static uint64_t read_cycles(void) { return now; }

/* Replacements for video.c's asm sites. */
static uint32_t mock_mstatus = 0x8u;                 /* MIE */
static void mock_fence(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
static void interrupt_at_kick(void);
static uint32_t mock_csrrci_mie(void) {
    interrupt_at_kick();
    uint32_t p = mock_mstatus;
    mock_mstatus &= ~0x8u;
    return p;
}
static void mock_csrrsi_mie(void) { mock_mstatus |= 0x8u; interrupt_at_kick(); }

static void write_back_started(void);
static uint32_t cleaned[3];                          /* bytes written back, per buffer */
void of_cache_clean_range(void *addr, uint32_t size) {
    for (int i = 0; i < 3; i++) {
        uintptr_t base = i == 0 ? FB0_BASE : i == 1 ? FB1_BASE : FB2_BASE;
        if ((uintptr_t)addr == base && size > cleaned[i])
            cleaned[i] = size;
    }
    write_back_started();
}
int  of_analogizer_is_enabled(void) { return 0; }
void of_term_printf(const char *fmt, ...) { (void)fmt; }
void of_term_set_display_mode(int mode) { (void)mode; }

#ifndef VIDEO_SOURCE
#error "VIDEO_SOURCE must name the asm-substituted video.c"
#endif
#include VIDEO_SOURCE

/* Modelled hardware. */
static uint32_t hw_display, hw_ready, hw_pending;   /* display slave swap slot */
static uint32_t fence_value;                         /* GPU_FENCE_REACHED */
static int      flip_queued;                         /* a CMD_FLIP is in the ring */
static uint32_t flip_idx, flip_token;
static uint64_t flip_drained_at;                     /* UINT64_MAX: never drains */
static int      menu_open;                           /* video_frozen */
static uint64_t menu_close_at = UINT64_MAX;
static unsigned cpu_kicks, irqs;
static int      in_irq;
static volatile uint32_t swap_shadow, swap_composed, fence_shadow, vsync_pending;
static volatile uint32_t other_regs[256];

static void hw_step(void) {
    now += ACCESS_CYCLES;
    if (swap_shadow != swap_composed) {              /* the CPU wrote FB_SWAP_CTRL */
        hw_ready = (swap_shadow >> 1) & 3u;
        hw_pending = swap_shadow & 1u;
        swap_composed = swap_shadow;
        cpu_kicks++;
    }
    if (menu_open && now >= menu_close_at)
        menu_open = 0;
    /* CMD_FLIP retires once its writes drained and the slot is free. */
    if (flip_queued && now >= flip_drained_at && !hw_pending) {
        hw_ready = flip_idx; hw_pending = 1; fence_value = flip_token; flip_queued = 0;
    }
    while (now >= next_vblank) {
        next_vblank += VBLANK_CYCLES;
        if (menu_open)
            continue;                                /* no consume, no vsync IRQ */
        if (hw_pending) { hw_display = hw_ready; hw_pending = 0; }
        vsync_pending = 1;
    }
    if (vsync_pending && (mock_mstatus & 0x8u) && !in_irq) {
        in_irq = 1;
        irqs++;
        uint32_t saved = mock_mstatus;
        mock_mstatus &= ~0x8u;
        vsync_pending = 0;                           /* irq.c clears W1C first */
        of_video_vsync_irq_service();
        mock_mstatus = saved;
        in_irq = 0;
    }
}

static void mode_size_access(void);
static volatile uint32_t *mock_reg(uintptr_t addr) {
    hw_step();
    if (addr == MODE_SIZE_ADDR)
        mode_size_access();
    if (addr == SWAP_CTRL_ADDR) {
        swap_composed = swap_shadow = (hw_display << 1) | hw_pending;
        return &swap_shadow;
    }
    if (addr == FENCE_ADDR) { fence_shadow = fence_value; return &fence_shadow; }
    if (addr == VSYNC_PENDING_ADDR) return &vsync_pending;
    return &other_regs[(addr >> 2) & 255u];
}

/* Display 0, previous frame fully presented, app drawing into buffer 1. */
static void reset(void) {
    hw_display = 0; hw_ready = 0; hw_pending = 0; flip_queued = 0;
    vsync_pending = 0;
    menu_open = 0; menu_close_at = UINT64_MAX; mock_mstatus = 0x8u;
    buf_display = 0; buf_draw = 1; buf_ready = -1; swap_kicked = 0;
    cpu_kicks = 0;
}

static void queue_flip(uint32_t idx, uint64_t drain_cycles) {
    flip_idx = idx; flip_token++; flip_queued = 1;
    flip_drained_at = drain_cycles == UINT64_MAX ? UINT64_MAX : now + drain_cycles;
}

static int acquire(uint32_t idx, uint64_t *elapsed) {
    uint64_t t0 = now;
    int next = of_video_acquire_next((int)idx, flip_token);
    hw_step();                                       /* observe a trailing write */
    *elapsed = now - t0;
    assert(next >= 0 && next < 3 && (uint32_t)next != idx && next != buf_display);
    return next;
}

static void advance_vblank(void) {
    now = next_vblank - ACCESS_CYCLES;
    hw_step();
}

/* Deliver VSYNC at the first interruptible boundary after the CPU store. */
static int interrupt_cpu_kick;
static void interrupt_at_kick(void) {
    if (interrupt_cpu_kick && (mock_mstatus & 0x8u) && swap_shadow != swap_composed) {
        interrupt_cpu_kick = 0;
        advance_vblank();
    }
}

/* Deliver VSYNC while of_video_flip() writes the picture back. */
static int vsync_in_write_back;
static void write_back_started(void) {
    if (vsync_in_write_back) {
        vsync_in_write_back = 0;
        advance_vblank();
    }
}

static void reset_presentation(int fixed) {
    reset();
    next_vblank = now + VBLANK_CYCLES;
    CONT1_KEY = CONT_TYPE_POCKET_BUILTIN << 28;
    vrr_ready_period_cycles = 0;
    vrr_update_cadence_from_period();
    of_video_set_refresh_vtotal(fixed ? VIDEO_VTOTAL_60HZ : 0);
}

static void check_presentation(int overlap, int delayed, int fixed) {
    uint64_t t;
    of_video_timing_t before, after;
    uint32_t expected_total = VIDEO_VTOTAL_60HZ + (fixed ? 0u : VRR_LATE_STRETCH_LINES);
    reset_presentation(fixed);
    of_video_get_timing(&before);
    queue_flip(1, 0);
    assert(acquire(1, &t) == 2);
    assert(hw_pending && timing_present_count == before.present_count);

    /* B replaces A. With overlap the GPU queues C before software sees B. */
    if (overlap)
        queue_flip(2, 0);
    if (delayed)
        mock_mstatus = 0;
    advance_vblank();
    if (delayed) {
        /* Poll while the interrupt is latched but cannot run yet. */
        if (overlap) {
            /* Acquire C before servicing B's IRQ. Its refresh target must
             * survive the delayed interrupt. */
            assert(acquire(2, &t) == 0);
            expected_total = VIDEO_VTOTAL;
            assert(expected_total != vrr_late_v_total);
        } else {
            of_video_wait_flip();
        }
        of_video_get_timing(&after);
        assert(!mock_mstatus && vsync_pending);
        assert(after.vblank_count == before.vblank_count);
        assert(after.present_count == before.present_count + 1);
        mock_mstatus = 0x8u;
        hw_step();
    }
    of_video_get_timing(&after);
    assert(!vsync_pending && after.vblank_count == before.vblank_count + 1);
    assert(hw_display == 1 && !!hw_pending == overlap);
    assert(after.present_count == before.present_count + 1 && after.last_presented_idx == 1);
    assert(after.last_flip_presented_us > before.last_vblank_us);
    assert(after.last_flip_presented_us <= after.last_vblank_us);
    assert(!vrr_recovery_fast && !vrr_repeat_phase);
    assert(VIDEO_VTOTAL == expected_total);

    if (!overlap)
        queue_flip(2, 0);
    if (!(delayed && overlap))
        assert(acquire(2, &t) == 0);
    assert(timing_present_count == after.present_count);
    advance_vblank();
    of_video_get_timing(&after);
    assert(after.present_count == before.present_count + 2 && after.last_presented_idx == 2);
    assert(after.last_flip_presented_us == after.last_vblank_us);
    assert(!cpu_kicks);

    /* A real repeat must still drive adaptive recovery exactly once. */
    advance_vblank();
    assert(timing_present_count == after.present_count);
    assert(vrr_recovery_fast == !fixed);
}

static void check_early_vblank(void) {
    uint64_t t;
    reset_presentation(0);
    advance_vblank();
    assert(vrr_recovery_fast);
    uint32_t before = timing_present_count;
    queue_flip(1, 0);
    assert(acquire(1, &t) == 2);
    /* Hardware can still consume once after the IRQ, before visible video. */
    hw_display = hw_ready;
    hw_pending = 0;
    of_video_wait_flip();
    assert(!vrr_recovery_fast && timing_present_count == before + 1);
    assert(timing_last_present_cycles == timing_last_vblank_cycles);
    advance_vblank();
    assert(vrr_recovery_fast && timing_present_count == before + 1);
}

static void check_cpu_flip(void) {
    reset_presentation(0);
    uint32_t before = timing_present_count;
    interrupt_cpu_kick = 1;
    of_video_flip();
    assert(!interrupt_cpu_kick && cpu_kicks == 1 && hw_display == 1);
    assert(timing_present_count == before + 1 && timing_last_presented_idx == 1);
    assert(!vrr_recovery_fast && buf_ready == -1 && buf_draw != buf_display);
    of_video_vsync();                                /* no-op swap */
    assert(timing_present_count == before + 1 && vrr_recovery_fast);
}

/* Two flips within one refresh, then a VSYNC during the second one's cache
 * write-back: it shows the first picture.  The app must get the third buffer,
 * not the one that just went on screen, also while the IRQ is still masked. */
static void check_vsync_during_write_back(int masked) {
    reset_presentation(0);
    of_video_flip();
    hw_step();                                       /* observe a trailing write */
    assert(hw_display == 0 && hw_pending && hw_ready == 1 && buf_draw == 2);
    vsync_in_write_back = 1;
    if (masked)
        mock_mstatus = 0;
    uint8_t *next = of_video_flip();
    hw_step();
    assert(!vsync_in_write_back && hw_display == 1 && hw_pending && hw_ready == 2);
    assert(vsync_pending == (uint32_t)masked);
    assert(buf_draw == 0 && next == of_video_get_surface());
    mock_mstatus = 0x8u;
    advance_vblank();
    assert(hw_display == 2 && buf_display == 2 && buf_ready == -1);
}

/* A mode change: when the new size is programmed, the shown buffer has to be
 * black in memory (written back) at both sizes, and all three at the new one;
 * the change itself then needs no flip and waits for no refresh. */
static uint32_t change_from, change_to;
static unsigned size_accesses;
static int blank(uint32_t idx, uint32_t bytes) {
    const uint8_t *p = (const uint8_t *)fb_addr[idx];
    if (cleaned[idx] < bytes)
        return 0;
    for (uint32_t i = 0; i < bytes; i++)
        if (p[i]) return 0;
    return 1;
}

static void mode_size_access(void) {
    if (!change_to)
        return;
    size_accesses++;
    assert(blank(hw_display, change_from > change_to ? change_from : change_to));
    for (uint32_t i = 0; i < 3; i++)
        assert(blank(i, change_to));
}

static void check_mode_change(uint16_t w0, uint16_t h0, uint16_t w1, uint16_t h1, int pending) {
    of_video_mode_t from = {w0, h0, 0, COLOR_MODE_RGB555, 0};
    of_video_mode_t to = {w1, h1, 0, COLOR_MODE_RGB555, 0};
    reset_presentation(0);
    change_to = 0;
    assert(of_video_set_mode(&from) == 0);
    if (pending) {
        of_video_flip();
        hw_step();
        assert(hw_pending && hw_display == 0);
    }
    for (int i = 0; i < 3; i++) {
        memset((void *)fb_addr[i], 0xA5, FB1_BASE - FB0_BASE);
        cleaned[i] = 0;
    }
    change_from = 2u * w0 * h0;
    change_to = 2u * w1 * h1;
    size_accesses = cpu_kicks = 0;
    uint64_t t0 = now;
    assert(of_video_set_mode(&to) == 0);
    change_to = 0;
    assert(size_accesses > 0 && cpu_kicks == 0 && !hw_pending);
    assert(now - t0 < (pending ? VBLANK_CYCLES + MS(1) : MS(1)));
    assert(hw_display == (uint32_t)pending);
    assert(buf_display == (int)hw_display && buf_draw != buf_display && buf_ready == -1);

    /* The first frame of the new mode goes up at the next refresh. */
    uint32_t drawn = (uint32_t)buf_draw;
    of_video_flip();
    advance_vblank();
    assert(hw_display == drawn && buf_display == (int)drawn && buf_draw != buf_display);
}

int main(void) {
    uint64_t t;

    /* A GPU that drains in 1 ms: no CPU swap. */
    reset(); queue_flip(1, MS(1));
    acquire(1, &t);
    assert(cpu_kicks == 0 && fence_value == flip_token && t >= MS(1) && t < MS(3));

    /* A 60 ms GPU frame (beyond the old 5 ms bound): wait for it, never
     * present the unfinished buffer. */
    reset(); queue_flip(1, MS(60));
    acquire(1, &t);
    assert(cpu_kicks == 0 && fence_value == flip_token && t >= MS(60));

    /* Back-to-back flips: CMD_FLIP holds until vsync consumes the pending
     * swap, so the fence arrives within a frame. */
    reset(); queue_flip(1, MS(1)); acquire(1, &t);
    queue_flip(2, 0);
    acquire(2, &t);
    assert(cpu_kicks == 0 && fence_value == flip_token && t <= VBLANK_CYCLES + MS(1));

    /* A system menu opens with a swap pending: vblanks and swaps freeze and
     * the next CMD_FLIP holds.  Acquire blocks for the whole 2 s menu. */
    reset(); queue_flip(1, MS(1)); acquire(1, &t);
    menu_open = 1; menu_close_at = now + MS(2000);
    unsigned irqs_before = irqs;
    queue_flip(2, MS(1));
    acquire(2, &t);
    assert(cpu_kicks == 0 && fence_value == flip_token && t >= MS(2000));
    assert(irqs - irqs_before <= 2);                 /* none counted while frozen */

    /* A wedged flip: give up after 30 displayed vblanks and queue the swap
     * from the CPU so the app degrades instead of hanging. */
    reset(); queue_flip(1, UINT64_MAX);
    acquire(1, &t);
    assert(cpu_kicks == 1 && hw_pending && hw_ready == 1);
    assert(t >= 29 * VBLANK_CYCLES && t <= 31 * VBLANK_CYCLES);

    /* Interrupts off: vblanks cannot be counted, so keep the short spin. */
    reset(); mock_mstatus = 0; queue_flip(1, MS(60));
    acquire(1, &t);
    assert(cpu_kicks == 1 && t < MS(60));
    reset(); mock_mstatus = 0; queue_flip(1, MS(1));
    acquire(1, &t);
    assert(cpu_kicks == 0 && fence_value == flip_token);

    puts("PASS: acquire waits for slow GPUs and paused menus, degrades only on a wedged flip");
    check_presentation(0, 0, 0);
    check_presentation(1, 0, 0);
    check_presentation(1, 0, 1);
    check_presentation(0, 1, 0);
    check_presentation(1, 1, 0);
    check_early_vblank();
    check_cpu_flip();
    puts("PASS: serial, overlapping, delayed IRQ and early-vblank flips count once, repeats recover");
    check_vsync_during_write_back(0);
    check_vsync_during_write_back(1);
    puts("PASS: a vsync during a CPU flip's write-back never frees the buffer it puts on screen");

    for (int i = 0; i < 3; i++) {
        void *want = (void *)fb_addr[i];
        assert(mmap(want, FB1_BASE - FB0_BASE, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == want);
    }
    for (int pending = 0; pending < 2; pending++) {
        check_mode_change(320, 240, 640, 480, pending);
        check_mode_change(640, 480, 320, 240, pending);
    }
    puts("PASS: a mode change shows only black and waits for no refresh");
    return 0;
}
