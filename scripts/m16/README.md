# SM-X710 • M16.1 display test

This is a local packaging step for gts9wifi on macOS 27.3 (26C5035r).
Start from the exact M15g-r10 boot image built from ff2afba066a5f05c8358d262a0f47c84e60f8245.
Running the original CI workflow alone does not generate this test image.
Do not put images, personal diagnostics or Data in Git.

## Build and verify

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
