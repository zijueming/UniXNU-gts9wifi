# SM-X710 • M16 display tests

This is a local packaging step for gts9wifi on macOS 27.3 (26C5035r).
Start from the exact M15g-r10 boot image built from ff2afba066a5f05c8358d262a0f47c84e60f8245.
Running the original CI workflow alone does not generate this test image.
Do not put images, personal diagnostics or Data in Git.

## Build and verify M16.1

Use Python 3.12, GNU mtools 4.0.48, the original TianoCompress executable,
the r10 stage folder and matching DarwinBoot host tests. Run from this folder on Linux.
The output path must be new. The verifier needs the UniXNU addon reader, GCC and libubsan.

```sh
python3 -B build.py "$R10_IMG" "$TIANO" release
python3 -B verify.py release "$R10_STAGE" "$DARWINBOOT" "$UNIXNU/scripts/addon-add-dir.py"
python3 -B analyze.py "$LOG_WINDOW" release/menu.toml
```

The repacker pins both inputs and checks the old FAT, menu and all 256 output blocks.
Kernel, ADT, trust cache, VROOT, boot firmware and scratch seed stay byte-identical.
Both XNU entries retain the r10 desktop graphics and persistent Data configuration.
Power logging is enabled. The GPU-off diagnostic and Data reset entries are omitted.

## Display test

The default X710M161 tag runs the system caffeinate utility with only -d through a
LaunchDaemon. X710M16B is the control with the same graphics configuration. On first
boot the addon installer writes Library/LaunchDaemons/org.unixnu.x710.display-awake.plist
to macOS Data. The file stays there after a boot image rollback. An unrecognized
boot tag makes the job exit successfully without requesting a display assertion.
The job changes no permanent power preference. A failed sysctl or failed service
is retried by launchd. See Apple's [caffeinate source](https://github.com/apple-oss-distributions/PowerManagement/blob/main/caffeinate/caffeinate.c)
and the [launchd guide](https://developer.apple.com/library/archive/documentation/MacOSX/Conceptual/BPSystemStartup/Chapters/CreatingLaunchdJobs.html).

Read the final 32 MiB of unixnu from recovery after each test. Use the exact menu
for that run. The 509-slot ring wraps in about 17 minutes. The message buffer
can also wrap. A missing message does not prove an event never happened.
Inspect per-boot counters and the physical panel separately. Verify the first live
frame, an advancing clock or other changing content, 30 minutes without input and
three cold boots. Record any dimming, blanking or composition freeze. If available,
check pmset -g assertions in macOS for caffeinate and PreventUserIdleDisplaySleep.
No firmware installation or reboot is performed by these scripts.

## M16.2 timing comparison

Pass --timing-test to build.py to make the M16.2 comparison image from the same
pinned r10 image. Omit the flag to reproduce M16.1. Verify each output with verify.py.
The X710M162 default requests vsync=60. X710M162C requests vsync=120. Both tags
enable the display assertion on this image. Both retain the same FP16, GPU, Metal,
Data, power logging and other settings. This changes the software refresh request
only. It does not program DSI or guarantee a particular physical refresh rate.
A stable picture must be verified on the device. If the panel visibly flickers,
stop the trial. A brief comparison with recovery and the boot menu helps localize
the first stage that flickers. No need to watch a flashing screen for a long period.

## M16.3 horizontal band diagnostics

The new probe lives in private, pinned copies of NativeLegacyDisplay. The shared
GOP checkout stays unchanged. The original blank, power and thermal paths remain
available. The two entries request the same software cadence and use the same
power assertion. They set dpu-scanout=0 and keep Metal rendering. On a matching
single-layer, full-screen RGhA swap the probe selects the CPU fallback used in
the baseline capture. The normal vsync-fixed default is 1. Neither entry programs
a panel rate. No other tag enables the probe.

* X710M163A, xb=1, runs a live desktop with one record per eligible conversion.
* X710M163B, xb=2, first runs 12 live conversions. The next eligible swap paints
  the 4 by 6 grid once. During the next ten seconds eligible swaps retire with
  zero bytes written and sample the existing image. Paint and hold do not
  increment CPU conversion counters. The next eligible swap after the interval
  resumes normal output. There is no independent repaint timer. A stalled
  producer can leave the grid visible longer. A blank, power-off request or an
  incompatible presentation path during the hold cancels the trial.

The host test requires Linux with GCC, Clang supporting arm64e, GNU patch, Python
3.12 and the pinned LF checkout of GopFramebuffer at
9c23b508716d5aef18e2cbc319fcb7c8c1e00444. Use the original r10 menu.

```sh
python3 -B test_bands.py "$GOP" "$R10_STAGE/menu.toml" host-results
```

This stages the two patches, compiles the extracted conversion and transfer
branch as a freestanding arm64e fragment, then runs it with ASan and UBSan.
The Linux harness replaces kernel services, timestamps and barriers. It executes
the BootLog row writer and parses synthetic SHLOG snapshots. The preview comes
from the rendered host buffer. Host timings, coherency, power behavior and
physical scanout cannot be inferred from this test.

A fresh macOS Stage 6 kernel from this revision is required. Keep the matching
runtime and persistent Data identity. Run the existing board preparation and
seal steps for the two generated menu entries before repacking. Supply the final
kernel.macho and seal.json plus the matching Stage 6 payload.json and inputs.json
in one local directory. Review any change to the Data seed, addon or trust cache
before proceeding. The repacker validates the staged digest, architecture,
probe markers and compatibility metadata. The original kernel is rejected.
This check depends on trusted build inputs. It does not perform kernel signing.

```sh
python3 -B build.py "$R10_IMG" "$TIANO" release3 --bands "$PREPARED"
python3 -B verify.py release3 "$R10_STAGE" "$DARWINBOOT" "$UNIXNU/scripts/addon-add-dir.py" --bands "$PREPARED"
python3 -B analyze.py "$LOG_WINDOW" release3/menu.toml > result.json
```

### Interpreting the records

Capture the log window after each boot before starting another run. A snapshot
retains up to 32 recent records. The analyzer deduplicates sequence numbers,
reports internal gaps, malformed lines and skipped samples, and leaves older
log formats unchanged. Empty samples give no information about the display.
Slot 1 through 4 denotes one of the first four observed surface pointers in this
boot. Slot 0 means untracked. Pointers can be reused. No pixel values or addresses
are written by the new report.

Each live record samples x = 320, 960, 1600 and 2240 every 8 rows above y = 800
and every 16 rows below it. The 600 points cover row groups starting at
0, 192, 384, 576, 800 and 1200. A near-black sample has all RGB codes at most 12.
The input uses the encoded half thresholds. CPU samples are the exact words
stored. GOP samples read those coordinates after the store barrier. The RGB
comparison ignores the high byte. Paint and hold compare against the fixed
pattern and have null source and CPU grids. write_us includes probe overhead
and the barrier. readback_us covers the post-write sampling pass.

Each mask uses bit 4*row+column. The dark mask requires at least half the
cell samples to be near black. The mismatch mask marks any unequal RGB sample.
run_y is the longest run with at least three dark columns per sampled row,
given as [first, exclusive end) in framebuffer coordinates. A dark desktop
can legitimately produce runs. Sparse sampling can miss transient changes.
A correct GOP readback cannot prove that scanout or the panel was correct.
Compare the A and B captures with an independent observation of the panel.

## M16.5 paired write experiment

Build a fresh matching Stage 6 kernel. Request `paired=True` together with
`bands=True, io_probe=True` in `menu_from`, and pass `--paired` with
`--io-stage` to build.py. Keep firmware and the GPU addon matched to the
reviewed kernel. The default profiles and the M16.4 menu remain unchanged
unless this option is selected.

* A (`X710M165`) packs adjacent BGRA pixels into one little-endian 64-bit
  store on 8-byte aligned bases and pitches. B (`X710M164`) uses the previous
  32-bit stores. B replaces the static grid in this profile only. Both retain
  the producer wait, 2560 × 1600 conversion, post-write barrier and 600 RGB
  comparisons per sampled frame. The byte count and lookup count stay the
  same. Check for a real change on the target before drawing conclusions.
* A reports `[display xs2]` with the five xs1 counters followed by completed
  paired and scalar fallback frame counts. These counters precede ring
  insertion. Missing, busy or ineligible samples cannot establish a speedup.
  B uses xs1. Use the exact extracted menu for both entries as the control
  tag is also used in the prior image.
* Only A appends a `gates1` suffix to completed io2 observations. The early
  and late samples read GCC and TLMM, without touching the peripherals again.
  The late sample follows 200 display transfer calls or a 75 s timeout on
  the existing board worker. Neither marker proves visible output. The main
  io2 fields remain the initial probe. Repeated SHLOG snapshots repeat the
  last publication. No additional clocks, rails or device drivers are enabled.
  Each sample has a validity bit, QUP and PCIe AP vote masks ordered as in
  their clock-off masks, GPIO44/45 mux nibbles, two clock-off masks,
  PCIe domains and pin bits. GCC offsets follow
  [SM8550 GCC](https://github.com/torvalds/linux/blob/master/drivers/clk/qcom/gcc-sm8550.c).
  A vote is a request and does not establish ownership, bus readiness or
  power. A clock can be gated by hardware while idle.

For the same visible scene and duration, use the sequence numbers in each
capture to select a continuous window independently. Retain any slow frames
and dark runs in that window. Compare the start rate, interval percentiles,
dark runs, RGB errors, fallback counts and sync timeouts. A CPU copy start
rate cannot establish panel refresh or application rendering rate.

```sh
python3 -B scripts/m16/cadence.py "$LOG_WINDOW" "$MENU" --first "$FIRST" --last "$LAST"
```
