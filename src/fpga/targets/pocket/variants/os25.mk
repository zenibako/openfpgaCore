#------------------------------------------------------------------------------
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileType: SOURCE
# SPDX-FileCopyrightText: (c) 2026, ThinkElastic <Think@Elastic.com>
#------------------------------------------------------------------------------
# Pocket variant: os25 (the default) — 2.5D games.
#
# Doom/Duke3D/ScummVM/Wolf + Quake1 SW alias: full feature set, full HW audio
# mixer, no hardware vertex-triangle.  Ships as os25.rbf_r.
#
# DEFS is the variant's ADDITIVE module list (docs/MODULES.md): a feature is
# PRESENT iff its INCLUDE_* macro is listed; everything else is off (zero
# cost).  core_top wires every gpu_core/periph param off these macros, so the
# gpu_core param defaults never apply here.  Dependency pull-ups
# (combine/xform ⇒ truecolor) live in core_top.  Each entry is forwarded to
# quartus_map as --verilog_macro=<NAME> via the generated per-job qsf.
#
# The variant's CPU config lives in
# src/fpga/vendor/vexriscv/configs/os25.cfg; its committed fitter seed in
# seeds/os25.seed.
#
# OS25 keeps: analogizer, full HW mixer, translucency, the palettized/
# colormap lane, column lists, compact span groups.  NO triangle path (edge
# walker folds away), NO truecolor/combine/xform, NO fast tex.  (Dropping
# INCLUDE_XFORM also sheds the previously-dead 0x50/0x51/0x4F cones os25
# used to synthesize via defaults.)  INCLUDE_4PLAYER wires APF dock slots
# 2/3 (cont3/cont4) through to the core so the firmware's keyboard/mouse
# decode (poll_hid_slots) sees real data instead of the tied-0 default;
# without it those slots are hardcoded 0 (core_top.v).

DEFS := INCLUDE_ANALOGIZER INCLUDE_HW_MIXER INCLUDE_TRANSLUC \
        INCLUDE_PALETTE INCLUDE_COLUMN_LIST INCLUDE_COMPACT_SPAN \
        INCLUDE_PARAM_SPAN_Q29 INCLUDE_4PLAYER INCLUDE_BANK_ROW_TRACK \
        INCLUDE_CPU_RING INCLUDE_GPU_WRITE_BURSTS EXCLUDE_GPU_COMMAND_DMA \
        INCLUDE_SPAN_DEDICATED_MULT INCLUDE_SDRAM_WRITE_PIPE \
        INCLUDE_SDRAM_MASKED_BURSTS INCLUDE_SDRAM_WHOLE_BURSTS \
        INCLUDE_GPU_CMAP_STORE INCLUDE_GPU_TEX_LINE64 \
        INCLUDE_GPU_SPAN_EARLY_HANDOFF INCLUDE_GPU_SPAN_PREP \
        INCLUDE_SDRAM_WQ_MLAB INCLUDE_CPU_WRQ_MLAB GC_ADAPTIVE_ARB \
        INCLUDE_GPU_CLAMP_PARALLEL INCLUDE_Z_COMPARE_PARALLEL \
        INCLUDE_SAVESTATE

# GC_ADAPTIVE_ARB: the CPU goes first at the SDRAM arbiter while the GPU command
# ring is short, but never twice in a row while another master waits. Simulated
# Doom II demo1 / demo3: -2.7 % / -4.1 % cycles per frame, identical pixels.
# INCLUDE_SDRAM_WQ_MLAB, INCLUDE_CPU_WRQ_MLAB: the GPU and CPU write queues in
# MLAB, same depth and latency. INCLUDE_GPU_CLAMP_PARALLEL and
# INCLUDE_Z_COMPARE_PARALLEL: same results and cycles, shorter compare paths.

# INCLUDE_GPU_SPAN_EARLY_HANDOFF: opaque depth-free parametric (long-form 0x48)
# records take the compact-lane early record handoff, so the next record's
# setup and perspective anchor pass overlap the previous record's pipe tail.
# Pixel output unchanged; see build/gpu-candidates/c_overlap.
# INCLUDE_GPU_SPAN_PREP: the next parametric record's setup products are
# computed during the current record's pixels (shadow walk on the dedicated
# span multipliers); see build/gpu-candidates/c_overlap_prep.

# Separate span products from the shared perspective DSP operand mux.
# Bit-exact and cycle-identical in Quake/Doom replays; paired seeds 15/20
# improve setup slack without additional M10K use. The fresh 2026-10-30
# seed 20 fit estimates 96.87 MHz: setup -0.323 ns, worst hold +0.078 ns;
# 15,490 ALMs and 296 M10Ks. 100 MHz still does not close timing.
# Fetch/FPU, clamp staging and audio/RAM trials did not improve this fit.
# 2026-11-17, /4 mixer mix-down and scanout sub-bursts: seed 25 estimates
# 96.16 MHz, setup -0.399 ns, worst hold +0.102 ns; 15,525 ALMs, 296 M10Ks.
# 2026-12-06, re-swept after the Pocket LCD read lead (LCD_H_READ_LEAD):
# seed 11 of seeds 5-20 (seeds/os25.seed) estimates 95.78 MHz, setup
# -0.478 ns, TNS -21.7 ns (main clock, both slow corners), worst hold
# +0.076 ns; 15,758 ALMs, 299 M10K, 28 DSP. The old seed 15 now gives
# -0.814 ns; 4 of the 16 seeds fail hold, mean setup -0.97 ns.

# CPU uploads reuse the existing GPU command ring and avoid SDRAM DMA reads.
# Gather masked framebuffer writes into SDRAM bursts; no triangle/depth
# combining logic or additional texture storage is required.
# Command-DMA removal requires the SDK's automatic CPU-ring selection.

# INCLUDE_GPU_CMAP_STORE: palookup (colormap) reads use their own 4 KB
# direct-mapped store in gpu_tex_cache (+5 M10K) instead of aliasing texture
# lines in the shared 16 KB cache.  Software invisible, byte-identical.
# Its tags are palookup-relative (6-bit hit compare); a GPU_PALOOKUP_BASE
# write therefore also flushes the texture cache.
# INCLUDE_GPU_TEX_LINE64: the 16 KB texture cache uses 256 x 64-byte lines
# (16-beat fills) instead of 1024 x 16-byte lines; tag RAM 1 M10K instead
# of 2.  Software invisible, byte-identical.

# CPU, textures, mixer samples and scanout can occupy different SDRAM banks.
# Preserve each bank's open row across master switches to avoid unnecessary
# PRECHARGE/ACTIVATE commands. See docs/POCKET_PERFORMANCE.md for measurements
# and the separate 90/100 MHz timing results.

# GPU framebuffer writes no longer hold the SDRAM slave until io_sdram's
# write-done: the slave releases a GPU queue write once io_sdram has accepted
# it (io_sdram latches write data at dispatch), so the next request already
# waits in io_sdram's queue.  The GPU's B still waits for the commit.
# Consecutive GPU framebuffer words that carry partial byte enables join the
# arbiter's native SDRAM burst like full words (DQM applies the byte enables),
# and a burst is drained once its final beat is queued instead of 2 + 6.

# CPU/GPU/SDRAM clock: 95 MHz (megafunctions/mf_pllram_95.v, listed in
# variants/os25.qsf).  100 MHz does not close timing on this variant; the
# SDRAM chip clock keeps the 216-degree phase of the 100 MHz tuning, refresh
# is rescaled (core_top.v), and CLK_FREQ_HZ (sysreg 0xD4) reports 95 MHz so
# the shared os.bin derives its timers from it.
# Saved seed (seeds/os25.seed), 2026-12-06: 9 of seeds 1-24 at 95 MHz,
# setup +0.065 ns, TNS 0, worst hold +0.061 ns, no negative slack on any
# clock or corner; 15,774 ALMs, 299 M10K, 28 DSP. It is the only seed of
# the 24 that closes (next: seed 16 -0.022 ns, seed 5 -0.078 ns; mean
# -0.40 ns, 2 fail hold), so re-sweep whenever os25 logic changes.
DEFS += INCLUDE_CLK95

# Opt-in 95 MHz profile. Keep the release CPU, seed and output intact.
# Seed 12 is a timing reference only. With MIF 341436a3 and QPROCS=4,
# setup slack is -0.280 ns and hold slack is +0.017 ns. Do not ship.
#   make build VARIANT=os25 OS25_OPTIMIZED=1
# The optimized profile also takes the fitter-only physical synthesis in
# pocket-speed.qsf. The 1.0 Pocket image adds the cached mixer: seed 14
# (seeds/os25-optimized-audio.seed), setup +0.115 ns, hold +0.025 ns.
#   make build VARIANT=os25 OS25_OPTIMIZED=1 AUDIO_BANK=1 QPROCS=4
ifeq ($(OS25_OPTIMIZED),1)
PROFILE_QSF ?= variants/pocket-speed.qsf
DEFS += POCKET_GUARD_FIRST_FETCH POCKET_LCD_PHASE POCKET_TEX_TIMING
# Allow a second masked burst to queue while the first drains.
DEFS += INCLUDE_GPU_WQ16 POCKET_GPU_DRAIN_AT_6
CPU_TIMING_PATCH := $(VEXII_DIR)/../os25-timing.patch
TIMING_CPU_IN_SHA := 96f23aa411026595a9d97174bb26ae61a744c3c720c6cb556048fce44d594922
TIMING_CPU_OUT_SHA := 8ebb9faf1c0cf73a8f6154f7a317142a91fcd4cca3b77d7b18d61214245c8ad1
endif

# Fork: INCLUDE_SAVESTATE is in the module list above; the committed seed
# was ranked upstream without it, so re-sweep before shipping. The
# OPTIMIZED profile needs VexiiRiscv 81842b2 (unpublished, issue #22).
