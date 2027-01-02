# SM-X710 M16.11 power and I2C identification

The release uses --io-stage <prepared> --paired --board --input-trial --id-first.
The first entry is the automatic STM ID check (X710M1611, xi=6). The second
entry retains the M16.6 observer (X710M166, xi=1). Allow the three-second
countdown to finish. The highlight interval is ten seconds. Neither release
entry scans for touches or starts HID. The five-entry laboratory menu also
contains an input experiment (xi=5) for use after successful identification.

Inspect the next matching SHLOG001 capture with scripts/m16/analyze.py and
the exact release menu before starting any other kernel. A successful
chip run ends at stage 28, with no cleanup, busy, HID or transfer errors.

## Power and communication evidence

After 200 display transfers, the worker samples the two touch LDOs twice,
50 ms apart, using SPMI0 v7 observer reads. L12B also supplies the display.
No rail is switched, reprogrammed or reset. Each pwr group contains
L12B.L14B in hex, before/after the delay. Each word packs EN_CTL, STATUS1
and the raw 16-bit setpoint. These fields cannot measure output voltage.
The ffffff01 through ffffff0d values are errors or unavailable data. See
rail_sample in the decoder. A final sample with no enable or status bit
and no pin enable selection stops at stage 38 before touching the bus.
Unavailable readings retain the previous guarded ID procedure.

The tries field has one digit per GPIO pair, left to right. Zero is unused.
Digits 1/2/3 mean write address, ID command or read address NACK on the
first read. Digits 4/5/6 mark the same phases on the second read. Digit 7
is a full signature pair, 8 a mismatch and 9 another transfer error.
After a clean NACK the first retry waits 10 ms. After a second clean NACK
the last pair waits 400 ms with both outputs released, uses longer clock
phases and compares SDA just after SCL rises and again before it falls.
Changes abort the attempt. This tests a combined delay and timing profile,
so success on that pair alone cannot distinguish the two effects.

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

The native GENI path retains the board's dedicated I2C pull and disabled
GPIO bias. Software I2C uses GPIO mux 0 with the additional GPIO pull-up
used in M16.8. In M16.9 the initial idle check could stop the worker before
the settling delay. Now a readable low after acquisition gets 35 ms with
both outputs disabled. Invalid reads abort. Recheck ownership and require
both lines high over four samples before attempting a pair. Only a NACK
followed by a complete STOP, release and a valid deadline can start a
new pair after a bounded delay. Allow at most three pairs. Discard a partial match.
A wrong signature, stuck line, timing fault or ownership loss stops the test.
The wait is a trial margin. It cannot power a controller whose supply is off.

## Laboratory input only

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
The optional retries=1 or 2 counts additional pairs started on either GPIO
entry since M16.9. Repeated final snapshots describe one worker result.

M16.10 appends lines=ABCD check=N fail=E on GPIO reports after waiting.
Each lowercase hex digit packs SDA (GPIO44, low two bits) and SCL (GPIO45,
high two bits). Each pin uses 0 for unsampled, 1 for low, 2 for high and 3
for invalid. Digit a means both high, 9 means SDA low, 6 means SCL low and
5 means both low. A and B are before and after pin configuration, C is the
first sample after settling and D is the most recent pre-pair sample.
E captures the failing observation, which can differ from D if a later
stability sample fails. Check 0 means no recorded line refusal, 1 invalid
after configuration, 2 initial guard failure, 3 retry guard failure, 4
ownership or configuration change and 5 an idle failure during ID transfer.
A zero check alone cannot confirm identity. Require stage 28 and cleanup=0.
Use the exact matching menu for each version, including M16.8 and M16.9.

The host tests simulate both edges of the wire protocol, failure exits,
input cancellation and packet handling. Only real hardware can validate
timing, chip state, orientation, UI response and keyboard availability.
