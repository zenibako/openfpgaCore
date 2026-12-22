# Host test for the SDK's log / QR helpers (of_deflate.h, of_qr.h, of_log.h).
#   make            build and run; needs a host cc and zlib (-lz)
# pq1_photo_check.py also reads the drawn codes back with zxing-cpp when the
# Python package is installed (pip install zxing-cpp pillow); otherwise it
# says so and passes.
#   make mem        of_mem.c byte-exact test (RV32 gcc + qemu-riscv32; skips if absent)

CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -I.. -fsanitize=address,undefined
BUILD   := build

.PHONY: all test clean
all: test

$(BUILD)/of_log_qr_test: of_log_qr_test.c ../of_deflate.h ../of_qr.h ../of_log.h | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@ -lz

$(BUILD):
	mkdir -p $@

test: $(BUILD)/of_log_qr_test
	$(BUILD)/of_log_qr_test $(BUILD)
	python3 pq1_photo_check.py $(BUILD)

clean:
	rm -rf $(BUILD)

# of_mem.c (fast memcpy/memmove/memset/memcmp): RV32 cross compiler + QEMU
# user mode.  `make mem` skips with a note when either is missing.
RV_CC   ?= riscv64-unknown-elf-gcc
QEMU_RV ?= qemu-riscv32
MEM_CFLAGS = -march=rv32imafc -mabi=ilp32f -O2 -Wall -Wextra -Werror \
	-ffreestanding -fno-builtin -nostdlib -static \
	-fno-tree-loop-distribute-patterns -ffunction-sections \
	-Wl,--gc-sections -Wl,-Ttext=0x20000000

.PHONY: mem
mem: | $(BUILD)
	@if ! command -v $(RV_CC) >/dev/null || ! command -v $(QEMU_RV) >/dev/null; then \
		echo "mem: skipped ($(RV_CC) or $(QEMU_RV) not found)"; exit 0; fi; \
	$(RV_CC) $(MEM_CFLAGS) of_mem_test.c ../of_mem.c -o $(BUILD)/of_mem_test.elf && \
	$(QEMU_RV) -cpu rv32,zicbom=true $(BUILD)/of_mem_test.elf
