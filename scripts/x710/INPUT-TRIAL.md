# SM-X710 finger input trial

Build on the M16.6 baseline with the same Stage 6 toolchain. Local packaging uses
`--io-stage <prepared> --paired --board --input-trial`. Verify the release against
the specific job and prepared kernel. Leave the old boot image available.

The default X710M166 entry still observes only. The optional X710M167
entry (xi=4) waits for 200 display transfer attempts, checks the command
database, votes for otherwise unused QUP1 clocks through the platform helper
and selects the SE4 pins. It needs inherited boot-on supplies, existing I2C
protocol and timing, idle FIFOs, masked IRQs and both bus lines high. It does
not program power rails, flash firmware, take over other drivers or issue a
controller reset. An available name in the database is not a voltage reading.
This is an experimental boot profile. Missing prerequisites stop the test.

After two matching device responses the worker registers a pointer with a
fixed accessibility shortcut, requests volatile scanning and polls for events.
This uses the ST-specific packet layout and scan mode described in the
[Linux input patch](https://lore-kernel.gnuweeb.org/all/be2daa2e-b99e-4a61-98d7-975356220020@ixit.cz/t/).
No character data, coordinates or counts are added to the diagnostic line.
The driver expects no other SE4 owner or concurrent QUP1 vote changes.
A stalled bus can require a reboot. Shutdown does not turn off shared rails.

For a landscape display, hold the top left for a second, lift, and hold the
bottom right for a second and lift. The two points select rotation. No clicks
are sent during calibration. If calibration does not finish within three
minutes the worker stops. Try moving and releasing on a harmless target.
Holding the upper right corner for one second and lifting requests the
[macOS accessibility shortcuts panel](https://support.apple.com/guide/mac-help/mchlp2975/mac).
Select Accessibility Keyboard there if available. Test editing and deletion
with non-sensitive input before relying on it. Neither login UI operation
nor the hardware has been validated by the host tests.

The analyzer reports only transition stages from [x710 input1]. The active
stage confirms calibration only. Full desktop interaction requires independent
testing. A regular keyboard cover, Bluetooth, USB and multi-touch gestures
are outside this trial.
