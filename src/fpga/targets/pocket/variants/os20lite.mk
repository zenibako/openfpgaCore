# os20lite — os20's dual-issue CPU without the GPU or Analogizer, 95 MHz.
# For ports that draw every pixel on the CPU (Butterscotch, Pico8Pocket,
# VVVVVV). An app that submits GPU work must use os20, os25 or os30: here the
# HW_FEATURES GPU bits read 0, GPU register writes are ignored and a fence
# never completes.
#
# What it buys: setup closes at 95 MHz, with about 2,900 fewer ALMs than os20,
# and the freed area takes a 512-entry BTB (configs/os20lite.cfg).
#
# INCLUDE_ANALOGIZER is left out for now, which also removes SNAC. The
# Analogizer output registers sit on a fabric clock mux, and that is where the
# remaining hold failures landed. To bring it back, add INCLUDE_ANALOGIZER
# here and re-sweep.
#
# POCKET_LCD_PHASE times LCD reads from the pixel phase and removes the
# clk_vid -> clk_core_49152 x_count capture, whose hold failed on some seeds.
#
# INCLUDE_TRANSLUC, INCLUDE_PALETTE and the *_GPU_* switches only configure
# gpu_core, so they are not listed. The SRAM controller goes with them.
DEFS := EXCLUDE_GPU POCKET_LCD_PHASE \
        INCLUDE_HW_MIXER INCLUDE_4PLAYER INCLUDE_BANK_ROW_TRACK \
        INCLUDE_SAVESTATE INCLUDE_CLK95
