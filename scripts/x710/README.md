# SM-X710 M16.4 display and radio diagnostics

M16.4 extends the M16-io branch. The default X710M164 entry waits for the
existing Adreno completion counters before reading the full-size half-float
source, via the display workloop retry timer. After a slow fence (250 ms)
or when the timer is missing it skips that presentation. [display xs1]
reports immediate, deferred, resumed, timed out and unavailable counts.
The global fences only cover submitted work. They cannot prove producer
ownership or correct panel timing. No donor display hardware is enabled.

The same entry uses xi=1 and xb=1 to collect read-only board observations.
BT fields in [x710 io2] include validity, GCC QUP2 SE6 clock-off and the
four mux fields of GPIO 76 through 79. Bluetooth enable and shared control
are bits 1 and 2 in the Wi-Fi pins field. No writes to the UART, reset
lines, clocks or rails are made by the observer. The existing active radio
drivers remain disabled. No pairing, scanning or network connection can
be inferred. The B grid and standalone diagnostics remain available.
Build and boot a new kernel for the combined entry.

## Profiles

| Entry | Selection | Scope |
| --- | --- | --- |
| xnu | X710M164, xb=1 xi=1 | GPU completion and live probes with read-only I/O observations |
| observe | X710IOP, xi=1 | Read clock, pin, I²C and PCIe handoff status only |
| identify | X710IOI, xi=2 | Same PCIe check, one STM device ID transaction if the bus is ready |
| events | X710IOE, xi=3, ti=<ID> | Same PCIe check, compare the ID, then collect touch counts for up to about 15 s |

The events entry is omitted unless an expected device ID was provided. Use the result of an actual identification run. The host tests have synthetic IDs. Keep the old Novatek and WCN7850 paths disabled. Power, reset, PHY, iATU and DMA programming are outside this stage.

Start with observe. A clock-gated engine or powered-down PCIe port is useful evidence. Do not proceed to the active test until the bus configuration and exclusive ownership are clear. The active paths assume an inherited, idle, FIFO-mode GENI I²C configuration, restored after a normal transfer. A controller-not-restored result means the clock, FIFO or idle check failed at teardown. Stop the experiment in that case. No FTS reset or scan-enable command is issued. A quiet controller can produce no events.

The event test waits at most about 75 s for two display transfer observations before starting. Those observations do not prove a visible desktop. Polls run on a separate worker. This is a bounded calibration run and does not implement continuous touch, palm rejection, gesture handling or HID dispatch.

## Reproduce locally

Use a Linux host with Python 3.12, GCC, g++, Clang with the arm64e target, llvm-size, patch and the two sanitizers. Run from the repo root with the pinned r10 menu and a clean copy of GopFramebuffer 9c23b508.

```sh
python3 -B scripts/x710/test_io.py "$R10_MENU" results-io
python3 -B scripts/m16/test_bands.py "$GOP" "$R10_MENU" results-display
python3 -B scripts/x710/firmware.py "$STOCK_QCA6490"
```

The firmware checker examines exactly eleven pinned files under the original vendor/firmware/qca6490 directory. It reads local files only. Keep vendor files outside Git and review other stock revisions separately. The eight board variants are distinct. Do not choose by suffix or rename an ELF file to board-2.bin.

For a macOS Stage 6 build follow [the M16 packaging notes](../m16/README.md). Use the exact menu from build.menu_from(old, bands=True, io_probe=True, touch_id=measured_id) for board preparation, with None for a first run. Provide the same optional ID to build.py. The kernel and all matched runtime files must be reviewed together. Do not substitute a kernel with mismatched ADT, addon, Data identity or trust cache.

```sh
python3 -B scripts/m16/build.py "$R10_IMG" "$TIANO" release-io --io-stage "$PREPARED"
python3 -B scripts/m16/verify.py release-io "$R10_STAGE" "$DARWINBOOT" "$UNIXNU/scripts/addon-add-dir.py" --bands "$PREPARED"
python3 -B scripts/m16/analyze.py "$LOG_WINDOW" release-io/menu.toml
```

The analyzer returns io.last and io.snapshots for these tags. A null last result means no valid observation. The [x710 io2] record is appended after filtering when the test is enabled. It contains scalar registers and counts only. Clock-off bits are M/S AHB, core, core 2x, SE4 for touch and slave AXI, master AXI, CFG AHB, AUX, pipe, Q2A for Wi-Fi in ascending order. The pin bits are WLAN enable, BT enable, SW_CTRL, PERST and WAKE. First raw quadrant uses 1 to 4 in row-major portrait order. Zero means no point. The PCI ID is only read on a live link with an existing matching outbound CFG0 mapping. Other layouts are deliberately skipped.

## References

- [Samsung Galaxy Tab S9 Wi-Fi device tree](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/sm8550-samsung-gts9wifi.dts)
- [Linux ath11k PCI hardware identification](https://github.com/torvalds/linux/blob/master/drivers/net/wireless/ath/ath11k/pci.c)
- [FTS1BA90A event format differences on SM-X710](https://kernelthread.org/series/20261108-b4-s6sy761-fts1ba90a-2ac94a78de25?v=2)
- [Linux S6SY761 command and event definitions](https://github.com/torvalds/linux/blob/master/drivers/input/touchscreen/s6sy761.c)

## M16.6 board inventory

Use `--io-stage <stage> --paired --board` only with a kernel built from this
branch. For staging, pass `bands=True, io_probe=True, paired=True, board=True`
to `menu_from`. The only XNU entries are X710M166 and X710M165.
They share the new kernel. The second selects the old display settings.
Keep the verified M16.5 image separately for rollback. The board menu
rejects --touch-id and omits the standalone I/O entries. The legacy kernel
tags remain available for other profiles.
Both use the M16.5 paired conversion, producer wait and readback checks.
Existing image menus remain byte-identical with the new flag omitted.
This profile does not program the Samsung display or activate radios or HID.

Only X710M166 appends `board2` to the final gates report. It reads the reserved
command database in aligned words, calls the existing QcomRpmh parser on
a private snapshot, and reports resource presence, pin direction, input
levels, hardware gating and missing prerequisites. This is a name lookup,
not an indication of measured rail voltage or permission to change power.
GPIO order is SDA, SCL, IRQ, WLAN_EN, BT_EN, SW_CTRL, PERST, CLKREQ, WAKE.
Input levels are raw, independent of the output latch. Hardware gating on
the two AHB branches may explain an idle clock-off bit. Preserve the strict
GENI and PCIe checks until the controller owner can confirm power and clocks.

The resource order is ldob12, ldob14, ldob15, smpg2, smpe4, smpg6, smpg4,
smpg5, ldoe1, ldoe3. Samsung's WLAN supply property for the PMU is empty.
Mainline lists S5G, which is tracked as a candidate only. Treat smpg4,
ldoe1 and ldoe3 as shared with storage, and ldob15, smpe4, smpg6, smpg4
as shared with Bluetooth. Ordinary enable or reset operations from the donor
board do not account for these users.

The analyzer still reads board1. Board2 appends two masks in board GPIO
order. Bits 3 and 6 indicate comparable WLAN_EN and PERST outputs (GPIO
mux and output enable), then their high output latches. Input and latch
are extracted from the same IO read. A null wifi_gpio_disagreement means
no eligible comparison. Check wifi_gpio_compared for partial coverage.
A mismatch flags uncertainty. Check board_stage, board_sample_complete
and board_sample_valid separately. A timeout can yield valid telemetry
without establishing desktop activity. Presence of a resource name, valid
telemetry and an empty blocker list cannot establish that hardware works.

The identifier acquisition template in X710Resources.h currently has a
host-only owner. Its simulated clock and mux acquisition calls the existing
GENI identification path, tests cleanup and never supplies a real hardware
ID. A live integration must provide serialized ownership, confirmed rails,
clock readiness, an idle I²C engine and reversible pin configuration.
Do not treat zero blockers as an authorization to write the controller.

References include [SM8550 pin control](https://github.com/torvalds/linux/blob/master/drivers/pinctrl/qcom/pinctrl-sm8550.c),
[SM8550 clocks](https://github.com/torvalds/linux/blob/master/drivers/clk/qcom/gcc-sm8550.c)
and [gts9wifi power supplies](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/sm8550-samsung-gts9wifi.dts).
