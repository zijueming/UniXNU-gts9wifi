# SM-X710 touch and Wi-Fi bring-up

M16-io is based on M16.3 (328bb89). These probes do not publish input events, load Wi-Fi firmware or enable the radio. The normal two display entries remain unchanged. Build and boot a new kernel to use the extra entries. A menu copied onto an M16.3 kernel cannot run these probes.

## Profiles

| Entry | Selection | Scope |
| --- | --- | --- |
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

The analyzer returns io.last and io.snapshots for these tags. A null last result means no valid observation. The new [x710 io1] record is appended after filtering when the test is enabled. It contains scalar registers and counts only. Clock-off bits are M/S AHB, core, core 2x, SE4 for touch and slave AXI, master AXI, CFG AHB, AUX, pipe, Q2A for Wi-Fi in ascending order. The pin bits are WLAN enable, BT enable, SW_CTRL, PERST and WAKE. First raw quadrant uses 1 to 4 in row-major portrait order. Zero means no point. The PCI ID is only read on a live link with an existing matching outbound CFG0 mapping. Other layouts are deliberately skipped.

## References

- [Samsung Galaxy Tab S9 Wi-Fi device tree](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/sm8550-samsung-gts9wifi.dts)
- [Linux ath11k PCI hardware identification](https://github.com/torvalds/linux/blob/master/drivers/net/wireless/ath/ath11k/pci.c)
- [FTS1BA90A event format differences on SM-X710](https://kernelthread.org/series/20261108-b4-s6sy761-fts1ba90a-2ac94a78de25?v=2)
- [Linux S6SY761 command and event definitions](https://github.com/torvalds/linux/blob/master/drivers/input/touchscreen/s6sy761.c)
