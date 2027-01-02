# SM-X710 M16.15 single-finger input trial

The release uses --io-stage <prepared> --paired --board --input-trial --touch-first.
The three-second countdown selects TOUCH (control, X710M1615, xi=5).
CHECK (chip, X710M1615, xi=6) stops after two matching IDs, with no scan
or HID. The M16.6 observer (xnu, X710M166, xi=1) is unchanged. The
highlight interval is ten seconds.

Inspect the next matching SHLOG001 capture with scripts/m16/analyze.py
and the exact release menu before starting another kernel. Check the
selected entry before interpreting the result. Only the isolated CHECK
run is expected to finish at stage 28.

## Power and communication evidence

After 200 display transfers the worker obtains two matching SPMI0 samples.
Both TOUCH and CHECK can submit active RPMh requests, and only from the exact
observed off configuration. A ready rail stays untouched. L12B also supplies
the display. Neither rail is switched off or reset. No sleep or wake vote is
issued. A failed second step leaves the IO vote in place until platform reset.

The worker resolves ldob12 and ldob14 from the board command DB. It uses
the shared apps DRV2 TCS2 lock and refuses an occupied TCS. Voltage and
PMIC5 LDO HPM precede the enable request. L12B uses 1800 mV. After IO
is verified the worker waits at least 1 ms before requesting 3300 mV
for L14B. Readback accepts 3300 or either adjacent PLDO selector, 3296
or 3304 mV. No other setpoint is requested. I2C is blocked unless both
rails have software enable and STATUS1 bit 7 set on two stable observations.
The first of these checks follows at least 15 ms of settling. Register
values cannot measure output voltage.

The pwr field records L12B.L14B before and after initialization. Each
word packs EN_CTL, STATUS1 and the raw 16-bit setpoint. Values ffffff01
through ffffff0d indicate errors or no sample. mid records the two rails
before enabling analog power. The low byte of init is supply::Reason in
X710Supply.h. Nonzero stops at stage 38 before I2C. Bits 8 and 9 identify
completed requests for IO and AVDD. The upper half is a driver diagnostic
and must not be used on its own as evidence of success. On timeout there
is no cancellation or retry of an outstanding request.

The Samsung SM8550 sources describe the [touch enable order](https://github.com/samsung-sm8550-tab/android_kernel_samsung_sm8550/blob/038b7c0528e25fea9849b56df821649abdea1b23/drivers/input/sec_input/sec_common_fn.c#L1147-L1155),
[VRM command ordering](https://github.com/samsung-sm8550-tab/android_kernel_samsung_sm8550/blob/038b7c0528e25fea9849b56df821649abdea1b23/drivers/regulator/rpmh-regulator.c#L722-L766)
and [active TCS control](https://github.com/samsung-sm8550-tab/android_kernel_samsung_sm8550/blob/038b7c0528e25fea9849b56df821649abdea1b23/drivers/soc/qcom/rpmh-rsc.c#L492-L574).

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
Keep the original boot backup and OrangeFox available.

## Electrical and timing assumptions

The Samsung device tree assigns GPIO44 and GPIO45 to the SE4 I2C controller
at 0xa90000. The touch device at 0x49 uses IRQ GPIO25 and boot-on regulators.
Regulator names are not proof of live supply voltage. Ready supplies and
exclusive access to this bus and its clock votes are required. The worker
does not route any IRQ, reset a chip, flash firmware,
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

## TOUCH operation

After power verification and two matching STM signatures, send only the
volatile setup sequence 30 61 00, wait 10 ms, send 62 then A0 00 01 and
wait 50 ms. Read 16-byte FIFO events using 60 and 61. An F3 C2 notification
with only the expected remaining-event count and zero padding is ignored.
Unknown mixtures can cancel input. No chip firmware is installed.
See the [Samsung STM driver](https://github.com/samsung-sm8550-tab/android_kernel_samsung_sm8550/blob/038b7c0528e25fea9849b56df821649abdea1b23/drivers/input/touchscreen/stm/fts1ba90a/fts_ts.c#L1647-L1657).

After the landscape login window is steady, wait about 20 seconds. Use
one finger about 1 cm inside the top left, hold for about 1.4 seconds and lift.
Within ten seconds hold the bottom right for about 1.4 seconds and lift.
The calibration window lasts 30 minutes from scan start. On acceptance,
the driver sends a hover at the center, without clicking. Tap a harmless
target. To try a drag, hold for half a second, slide slowly and lift.
Avoid the top-right corner during normal tests. A deliberate hold there
requests Option-Command-F5 after calibration. This fixed shortcut cannot
guarantee an on-screen keyboard. No password is needed for the test.

## Diagnostics

The input2 line has no coordinates, characters, or per-key counts.
Use scripts/m16/analyze.py with the matching menu and binary log.
Paths 0, 1 and 2 indicate pre-selection, GENI FIFO and GPIO I2C.
Stage 28 means both IDs matched in the isolated test. In the full test
16 means scan accepted, 37 a finger was seen and 17 calibration completed.
The cumulative touch field is hexadecimal. Masks 01, 02, 04, 08 record
successful scan setup transfers, a recognized finger, the first accepted
corner and completed calibration. Masks 10, 20, 40 indicate submission
of a press, release and drag. A missing pointer HID can still produce
scan and finger evidence at stage 14. An ACK alone does not prove events.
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
A zero check alone cannot confirm identity. For CHECK require stage 28 and cleanup=0.
Use the exact matching menu for each version, including M16.8 and M16.9.

The host tests simulate both edges of the wire protocol, failure exits,
input cancellation and packet handling. Only real hardware can validate
timing, chip state, orientation, UI response and keyboard availability.

## M16.15 FIFO timeout recovery

The first 16-byte 0x60 read retains its 54 ms deadline. The 0x61
continuation gets a 48 ms progress window renewed on accepted bytes.
The entire read is bounded by 48 ms plus 1 ms per requested byte.
The driver checks deadlines at byte boundaries and on completion.
An ACK arriving after the deadline cannot extend it. Clock stretching is bounded by
1000 samples with a 2 microsecond delay and regular ownership checks.
No clock or data line is driven high.

Only a byte or final transfer deadline with confirmed STOP, release and
a valid idle bus can request a FIFO clear. Discard both the first event
and any partial continuation. Release a held button, discard the pending
gesture and corner, and preserve an already established rotation. Send
62 at most twice per session. Restart at 60, drain to an all-zero packet
within 2500 ms and wait for a new press. A stuck clock, lost ownership,
NACK or missing STOP cannot enable this recovery.

Optional evt=hhhhhhhh.llllllll records the last failed FIFO read. In the
high word, bits 31..24 are the command, 23..20 the original WireError,
19..16 the first delay category (0 none, 1 SCL, 2 byte, 3 end), 15 a
verified STOP and 14..0 elapsed milliseconds saturated at 32767. The low
word gives completed clears in 31..28, requested length in 27..16 and
accepted bytes in 15..0. This is not a FIFO dequeue index. A clear
does not confirm resynchronization. A release report can be issued for
error cleanup. No coordinates or actual event contents are logged.

## Calibration checks

Measure the minimum hold from the end of the press batch to the start
of the release batch. The transfer itself cannot supply the missing
hold time. On completing calibration, ignore the rest of that batch
before sending the center hover. A new press can start in a later read.

Optional cal=hh records cumulative refusal reasons during calibration.
Bits 01 and 02 flag mixed or non-normal input and an unexpected C2
notice, respectively. Bit 04 covers overlapping presses or contacts.
Bit 08 marks excess motion, 10 a short hold, 20 a long hold or timeout,
40 a hold outside the two corners, and 80 repeating the same corner.
The mask remains available after calibration. It carries no coordinates,
gesture sequence, event payload, key values or contact counts.
