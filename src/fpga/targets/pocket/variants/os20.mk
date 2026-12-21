# os20 — 2D / dual-issue Pocket variant, 95 MHz CPU/GPU/SDRAM (INCLUDE_CLK95,
# end of file). The PLL and CLK_FREQ_HZ sysreg select 95 MHz; firmware derives
# timers from that register. CPU geometry lives in configs/os20.cfg.
# GPU cuts plus radix4/physical optimizations, /4 mixer mix-down, SDRAM
# open-row tracking and scanout sub-bursts: seed 25 estimates 94.66 MHz,
# setup -0.564 ns at 100 MHz, worst hold +0.074 ns across four corners.
# 16,005 / 18,480 ALMs; the 94 MHz trial goal is met, 100 MHz is not closed.
# Retained GPU cycles are unchanged; the CPU divider uses fewer iterations.
# The mixed CPU/IRQ test takes 5.516% fewer cycles (not a game FPS result).
# Both ports render on the CPU. Diablo's optional GPU=1 probe also uses
# affine colormapped spans and uploads its blend table, so retain those.
# Neither client submits GPU perspective or depth-tested spans.
# Saved seed (seeds/os20.seed), 2026-12-06: 13, re-swept after the Pocket
# LCD read lead (LCD_H_READ_LEAD) changed the shared scanout and core_top.
# Seeds 9-24 at 100 MHz: seed 13 setup -0.767 ns, TNS -79.5 ns (main clock,
# both slow corners), worst hold +0.069 ns; 16,137 ALMs, 294 M10K, 22 DSP.
# The old seed 18 now gives -0.843 ns and fails hold (-0.170 ns); 8 of the
# 16 seeds fail hold, mean setup -1.20 ns. Timing is not closed at 100 MHz.
DEFS := INCLUDE_ANALOGIZER INCLUDE_HW_MIXER INCLUDE_TRANSLUC \
        INCLUDE_PALETTE INCLUDE_4PLAYER INCLUDE_BANK_ROW_TRACK INCLUDE_SAVESTATE \
        EXCLUDE_GPU_PERSPECTIVE EXCLUDE_GPU_DEPTH INCLUDE_GPU_CLAMP_PIPE

# CPU/GPU/SDRAM clock: 95 MHz (megafunctions/mf_pllram_95.v, listed in
# variants/os20.qsf).  100 MHz does not close timing on this variant; the
# SDRAM chip clock keeps the 216-degree phase of the 100 MHz tuning, refresh
# is rescaled (core_top.v), and CLK_FREQ_HZ (sysreg 0xD4) reports 95 MHz so
# the shared os.bin derives its timers from it.
# Saved seed (seeds/os20.seed), 2026-12-06: 33 of seeds 1-48 at 95 MHz,
# setup -0.024 ns on one endpoint at the slow 85C corner only (slow 0C
# +0.123 ns), TNS about 0, worst hold +0.023 ns; 16,166 ALMs, 294 M10K,
# 22 DSP; estimated 94.83 MHz. Accepted as good enough: none of seeds 1-96
# closes (seed 54 -0.010 ns fails hold; next valid: seed 59 -0.098 ns, seed
# 19 -0.098 ns). The limit is one path inside the dual-issue CPU (lane 1
# SRC1 -> lane 0 SRC2). Tightening the clock by 0.15 ns for the fitter only
# made seeds 29-36 worse (mean -0.43 -> -0.56 ns).
DEFS += INCLUDE_CLK95

# Opt-in 95 MHz profile. Keep the release CPU, seed and output intact.
# Seed 59 is a timing reference only. With MIF 341436a3 and QPROCS=4,
# setup slack is -0.282 ns and hold slack is +0.009 ns. Do not ship.
#   make build VARIANT=os20 OS20_OPTIMIZED=1
# The 1.0 Pocket image adds the cached mixer: seed 77
# (seeds/os20-optimized-audio.seed) passes all 128 checks, setup +0.028 ns,
# hold +0.025 ns. 1 of 77 seeds closed (seed 50 met setup but not hold).
#   make build VARIANT=os20 OS20_OPTIMIZED=1 AUDIO_BANK=1 QPROCS=4
ifeq ($(OS20_OPTIMIZED),1)
DEFS += POCKET_GUARD_FIRST_FETCH POCKET_LCD_PHASE POCKET_TEX_TIMING
# Accumulate masked writes into complete SDRAM bursts, retaining late B.
# Use the linear combiner flush to avoid the 256-bit dirty bitmap.
DEFS += INCLUDE_GPU_MASKED_GATHER INCLUDE_SDRAM_MASKED_BURSTS INCLUDE_SDRAM_WHOLE_BURSTS
DEFS += INCLUDE_SDRAM_WQ_MLAB INCLUDE_CPU_WRQ_MLAB
CPU_TIMING_PATCH := $(VEXII_DIR)/../os20-timing.patch
TIMING_CPU_IN_SHA := f392060fabe8531dc94bc79e1c94ea204fa7f9a16cbeda42b269497d0b3ce9ad
TIMING_CPU_OUT_SHA := 0db2d36e6ed905c5618ee9d42ad86efd1175e1e56c75bd0eb363ed529222fe6d
endif

# Fork addition: INCLUDE_SAVESTATE (APF save states / sleep) on top of
# upstream's os20 module list. The committed seed was ranked upstream
# without it; re-sweep before shipping. The OPTIMIZED profiles need the
# CPU generated from VexiiRiscv 81842b2, which upstream has not published
# (fork pins 580b76c, issue #22), so the fork builds the standard profile.
