# SM-X710 M16.9 input trial

The first menu entry keeps the M16.6 display and resource observer settings.
Both other entries use X710M169, the same display path and the same kernel.
Use the third entry (xi=6) first. It stops after two matching STM chip ID
reads. It does not send a scan command or attach HID devices. Inspect
SHLOG001 for identified, the selected path, and successful cleanup.
The second entry (xi=5) repeats both reads before enabling the input trial.
The ID-only test and the full test are independent boots.

Only use the prepared SM-X710 image for this tablet's existing layout.
The packaging options are --io-stage <prepared> --paired --board --input-trial.
Keep the original boot backup and OrangeFox available.

## Electrical and timing assumptions

The Samsung device tree assigns GPIO44 and GPIO45 to the SE4 I2C controller
at 0xa90000. The touch device at 0x49 uses IRQ GPIO25 and boot-on regulators.
Regulator names are not proof of live supply voltage. Inherited supplies and
exclusive access to this bus and its clock votes are required. The worker
does not change any regulator, route any IRQ, reset a chip, flash firmware,
program GPI DMA or write a DMA descriptor. It samples the SE for activity.
These samples cannot exclude a future concurrent firmware user.

An I2C engine with usable FIFO retains the GENI path. Only on I2C with the
FIFO-disabled flag, neutral GPIO mux and no observed activity does the worker
attempt open-drain software I2C. See the upstream [SM8550 pin configuration](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/sm8550.dtsi#L4930-L4935)
and [GENI status fields](https://github.com/torvalds/linux/blob/master/include/linux/soc/qcom/geni-se.h).
Pin outputs only pull low. The released bus must read high with the board pull
configuration. A timeout or contention aborts the transaction. A stalled
controller or failed cleanup can require a reboot. Do not retry under a busy
controller. The software path can add CPU load and has no hardware timing guarantee.

### GPIO identification

Use the dedicated I2C pull with the separate GPIO bias disabled, matching
the active SDA/SCL settings in the board device tree. Sample both lines,
allow 35 ms to settle, then recheck ownership and bus state. Only a NACK
followed by a complete STOP, release and a valid deadline can start a
new pair after 10 ms. Allow at most three pairs. Discard a partial match.
A wrong signature, stuck line, timing fault or ownership loss stops the test.
The wait is a trial margin. It cannot power a controller whose supply is off.

## Input

After the landscape login window is steady, wait about 20 seconds. Hold
top left for one second and lift. Within ten seconds hold bottom right for
one second and lift. Calibration is silent and expires after three minutes.
Try a harmless tap and release. Hold the top right for one second and lift
for Option-Command-F5. The corner is reserved. Tap the system Accessibility
Keyboard option if present and test deletion of dummy input before login.
The keyboard HID only sends that fixed shortcut and its release.
It cannot ensure the operating system presents a keyboard at login.
Neither physical keyboard covers nor Bluetooth keyboards are included.

## Diagnostics

The input2 line has no coordinates, characters, or per-key counts.
Use scripts/m16/analyze.py with the matching menu and binary log.
Paths 0, 1 and 2 indicate pre-selection, GENI FIFO and GPIO I2C.
Stage 28 means both IDs matched in the isolated test. In the full test
16 means scan accepted, 37 a finger was seen and 17 calibration completed.
HID bits 1, 2 and 4 indicate event driver load or presence, pointer start
and shortcut device start. Bits 8 and 16 indicate successful pointer and
shortcut report submission. Bit 32 signals a shortcut failure.
Successful submission does not establish desktop response.
Busy bits 1, 2, 4, 8, 16 and 32 indicate a protocol change, active GENI,
active DMA, pending GENI IRQ, pending DMA IRQ or IRQ pin ownership.
The cleanup flag is separate from the failure stage.
On an ID-only GPIO NACK, idtry=1 or 2 locates the read in the final pair.
nack=1, 2 or 3 indicates the write address, ID command or read address.
A trailing retries=1 or 2 counts additional pairs started on either GPIO
entry. It is absent before a retry and in earlier versions. Repeated final
snapshots describe one worker result. Use the matching M16.8 menu to
decode older input2 logs, which cannot identify the rejected byte.
The host tests simulate both edges of the wire protocol, failure exits,
input cancellation and packet handling. Only real hardware can validate
timing, chip state, orientation, UI response and keyboard availability.
