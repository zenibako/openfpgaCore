#!/usr/bin/env python3
"""Reads the codes of_log_qr_test drew (build/*.pgm) with zxing-cpp, as a
phone photo would be read, and checks each against the payload it was made
from (build/*.txt). Skips when zxing-cpp or Pillow is not installed."""

import pathlib
import sys

try:
    import zxingcpp
    from PIL import Image
except ImportError:
    print("pq1_photo_check: zxing-cpp/Pillow not installed, skipped")
    sys.exit(0)

build = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "build")
images = sorted(build.glob("*.pgm"))
failed = 0
for image in images:
    want = image.with_suffix(".txt").read_text()
    results = zxingcpp.read_barcodes(Image.open(image))
    got = results[0].text if results else None
    ok = got == want
    failed += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {image.name}: {len(want)} chars")
print(f"=== Results: {len(images) - failed} passed, {failed} failed ===")
sys.exit(1 if failed or not images else 0)
