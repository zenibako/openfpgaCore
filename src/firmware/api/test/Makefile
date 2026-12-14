# Host test for the SDK's log / QR helpers (of_deflate.h, of_qr.h, of_log.h).
#   make            build and run; needs a host cc and zlib (-lz)
# pq1_photo_check.py also reads the drawn codes back with zxing-cpp when the
# Python package is installed (pip install zxing-cpp pillow); otherwise it
# says so and passes.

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
