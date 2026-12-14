# Pocket audio mixer

OS20, OS25 and OS30 can use the same firmware. All three keep 32 voices,
linear interpolation, volume ramps, group controls and 48 kHz stereo output.
Existing applications retain the same service slots and voice-table stride.
Two optional services let newer applications publish immutable effects.

| Build option | Mixer | When to choose it |
|---|---|---|
| Default | Original OS20/OS25 or compact OS30 | Existing FPGA configuration |
| `AUDIO_COMPACT=1` | Compact, uncached | Reduce logic on OS20 and OS25 by sharing position arithmetic and storing voice state in RAM. Standard OS30 already uses this design. |
| `AUDIO_BANK=1` | Compact with 32 bytes of PCM per voice | Reduce SDRAM contention for preloaded SoundFont notes and immutable game effects. This costs one additional M10K over compact. |

The bank option takes precedence if both are set. The Pocket Makefile gives
each new configuration a separate job, bitstream name and sweep seed file.
For example, the standard OS25 bank job is `bld/os25-audio` and the compact
job is `bld/os25-compact`. Until a sweep saves a seed the project uses its
parent's seed. A parent seed does not guarantee timing for another design.

For the OS30 bank build and its timing report, run

```sh
make -C src/fpga/targets/pocket build VARIANT=os30 AUDIO_BANK=1 QPROCS=4
make -C src/fpga/targets/pocket timing VARIANT=os30 AUDIO_BANK=1
```

Use the matching `firmware.mif` and `os.bin` from one link. The BRAM trap
handler uses the link-time addresses of the IRQ and syscall handlers.
Updating just the kernel can leave those addresses stale. Check setup,
hold, recovery, removal and minimum pulse width at every corner before
using an image. The CPU/GPU optimization flags can be combined with the
audio options. Each combination needs its own timing check.

### Initial 95 MHz fits

Quartus Prime Lite 25.1, four workers, shared firmware MIF with SHA-256
prefix `b5d37503`. The mixer ALMs come from the full-core hierarchy.
Setup and hold show worst whole-core slack across corners, in ns.

| Variant | Mixer | Seed | Mixer ALMs | Mixer M10Ks | Setup | Hold |
|---|---|---:|---:|---:|---:|---:|
| OS20 | Compact | 33 | 717.9 | 5 | −0.412 | −0.014 |
| OS20 | Bank | 33 | 888.3 | 6 | −0.455 | +0.045 |
| OS25 | Compact | 9 | 685.7 | 5 | −0.428 | −0.011 |
| OS25 | Bank | 9 | 791.8 | 6 | −1.462 | +0.068 |
| OS30 | Bank | 36 | 760.8 | 6 | +0.011 | +0.121 |

OS30 bank passed all 144 reported checks. Its margin is narrow and
hardware playback is unverified. The OS20 and OS25 trials need further
timing work before deployment. Their worst bank setup paths were in
the OS20 CPU and OS25 GPU. The minimum setup slack for paths starting
or ending at mixer registers was positive in all five builds.

### Firmware with immutable effects and presentation fixes

The Pocket link with MIF SHA-256 prefix `6d770f95` and kernel prefix
`75db0c2a` moved the handlers referenced by the previous boot image.
Keep these artifacts together. For an existing hardware fit, update the
project's boot MIF using Quartus CDB, repeat STA and reassemble the RBF.
Rebuild hardware from source whenever RTL or fitter settings change.

The following two 95 MHz fits passed again after the MIF update. Each used
`AUDIO_BANK=1` and four Quartus processors. The original fits used MIF
`b5d37503`. A fresh placement can produce different results.

| Profile | Seed | Setup (ns) | Hold (ns) | Reported checks passed |
|---|---:|---:|---:|---:|
| OS25 with `OS25_OPTIMIZED=1 PROFILE_QSF=variants/pocket-speed.qsf` | 14 | +0.115 | +0.025 | 128/128 |
| OS30 standard Half-Life profile, `OS30_OPTIMIZED=0` | 36 | +0.011 | +0.121 | 144/144 |

The optimized OS30 burst profile limits the CPU wait to four competing
grants when the command ring is backed up. This setting trades GPU time
for shorter CPU waits. It missed setup in the two tested fits, so the
passing OS30 image above retains standard arbitration. The OS20 combined
profile also lacks a passing fit. Quartus reports unconstrained paths on
the Pocket projects. Check the STA report and validate on hardware.

## Which reads are safe to cache

The boot loader validates and filters the bank, flushes it, and reads back
one byte per cache line once. It publishes only the reserved sample-data
range to the mixer HAL. Repeated notes inside that range skip the CPU
writeback. A cached mutable buffer, bank metadata or a partially overlapping
buffer still uses the normal writeback path. Relaunch clears the trust grant.

Voice CTRL bit 4, `MIX_VOICE_CTRL_IMMUTABLE`, permits read-ahead. The HAL
sets it for word-aligned PCM inside the published bank and for explicitly
immutable, word-aligned effects below the reserved audio area. Earlier
mixers ignore this bit. Direct MMIO users should leave it clear for mutable
data. Writes to CTRL, ADDR or POS invalidate the voice's line, including
when reusing the same address.

The cached mixer requests eight aligned words only if at least 16 source
frames precede and follow the current frame. It uses normal reads near
allocation boundaries, across a line or loop seam, and for all streams.
This conservative rule also applies to stereo. A failed fill drains the
burst and retries the original tap read. At integral positions the second
tap is unnecessary. A voice with both current gains at zero still advances,
ramps, loops and retires while skipping sample reads.

## Immutable game effects

After decoding a mono effect to signed 16-bit PCM, publish it once. This
flushes the CPU cache and reads back each cache line through the cached
alias to drain writebacks. Save the returned playback pointer alongside the
original allocation. Pass counts in samples.

```c
const uint8_t *playback = of_mixer_publish_immutable_pcm(pcm, count);
/* Each trigger can now reuse playback. */
of_mixer_handle_t h = of_mixer_alloc_immutable_for_group_h(
    OF_MIXER_GROUP_SFX, playback, count, rate_hz, priority, volume);
```

Keep the PCM unchanged until every voice referencing it stops. Free only
the original allocation. Publish again after editing or replacing the data.
The OS keeps no list of trusted app addresses. The grant belongs to one
voice binding and an ordinary retrigger clears it. Publication alone, an
uncached pointer, or a particular group never opts a game sample into
read-ahead. An application that already flushes, drains and retains an
uncached playback alias can call the immutable allocator directly.

Both SDK helpers check the service table length and optional entries.
On older firmware they use the original pointer and grouped allocator.
Existing game binaries keep their previous playback behavior. Rebuild
games to use these helpers. Keep mutable effects, music refill buffers
and streaming audio on their original APIs.

## Streams

Voice 31 reads the producer ring directly. For one stereo source, pass its
native rate to `of_audio_stream_open(rate_hz)` and submit interleaved signed
16-bit pairs with `of_audio_stream_write`. The existing 48 kHz path stays at
48 kHz. A producer mixing several sources must supply its actual mix rate.
Calculate buffered time from the submitted rate when synchronizing video.

The HAL copies aligned pairs with a single word load and store. A halfword
fallback handles unaligned source words. It publishes WPTR once after both
spans of a wrap. When reopening, the producer and consumer start at the same
stopped position, including on hardware whose position readback changes
only as playback advances.

## Regression checks

```sh
python3 tools/check_mixer_ownership.py --target pocket --output build/audio-checks/pocket
python3 tools/check_mixer_ownership.py --target mister --output build/audio-checks/mister
make -C src/fpga/test audio audio-mixer audio-mixer-mister audio-mixer-bank axi-periph
python3 tools/check_pocket_memory_contention.py --profile os30-optimized \
  --audio-bank --effect-stream --output build/effects-os30
for variant in os20 os25 os30; do
  python3 tools/check_pocket_memory_contention.py --profile "$variant" --audio-bank \
    --voices 9 20 32 --output "build/audio-checks/$variant"
done
```

The bank regression compares sample values, active masks and end interrupts
in playback order against the original mixer. The `--effect-stream` case
checks PCM equivalence with read-ahead enabled and disabled for 16 looping
mono effects alongside a 22.05 kHz stereo stream. The contention test uses fixed
CPU/GPU transfers, scanout and a modeled 48 kHz consumer. It reports CPU
completion cycles, requests, eight-word fills, transferred words and
underruns. Compare requests per output frame when run lengths differ.
For a baseline, omit `--audio-bank` or use `--audio-compact` with its own
output directory. These simulations measure memory service. Game FPS,
decoder cost and physical audio timing require a hardware test.
