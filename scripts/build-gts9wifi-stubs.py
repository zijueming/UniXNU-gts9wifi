#!/usr/bin/env python3
"""Build strong default board hooks for Stage 5 SM-X710 (gts9wifi) arm64e kernel link.

Strong definitions (with hidden visibility on board-internal hooks) prevent ld64/-fixup_chains
from emitting runtime weak-bind imports in LC_DYLD_CHAINED_FIXUPS (which XnuPrelink kc_image.py
rejects), while unixnu_kernel_stack_shift remains a strong external symbol for reviewed_sites().
"""
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path.cwd().resolve()
sys.path.insert(0, str(ROOT / "scripts"))
from kernel_target import TRIPLE, check_object  # noqa: E402

STUB_SOURCE = r"""
#include <stdint.h>
#include <stdbool.h>
#include <sys/types.h>
#include <mach/boolean.h>
#include <mach/vm_param.h>

#define HIDDEN_DEFAULT __attribute__((used, visibility("hidden")))

/*
 * Bound by XnuPrelink reviewed sites (fixtures/fileset-26C5035r-symbols.json)
 * for AMFI CoreEntitlements _CEElementIterate's PAGE_SHIFT_CONST stack check.
 * Must remain strong external (non-weak, non-hidden) so native.symbols() exports it
 * without generating a weak-def chained fixup import.
 */
__attribute__((used)) uint32_t unixnu_kernel_stack_shift =
#ifdef KERNEL_STACK_SIZE
    (uint32_t)__builtin_ctzl((unsigned long)KERNEL_STACK_SIZE);
#elif defined(__ARM_16K_PG__) && __ARM_16K_PG__
    14u;
#else
    15u;
#endif

/* Override weak defaults in XNU patches with strong definitions. */
__attribute__((used)) char PE_builtin_boot_args[] = "";

__attribute__((used)) void *unixnu_dt_property_fallback(
    const void *entry,
    const char *key,
    const void *caller) {
    (void)entry;
    (void)key;
    (void)caller;
    return 0;
}

HIDDEN_DEFAULT void (*arm64_platform_sleep_hook)(boolean_t boot_cpu) = 0;
HIDDEN_DEFAULT boolean_t (*arm64_platform_idle_enter_hook)(
    void *cpu_id,
    boolean_t no_local_timer,
    boolean_t (*migrate_local_timers)(void)) = 0;
HIDDEN_DEFAULT void (*arm64_platform_idle_resume_hook)(void *cpu_id) = 0;

HIDDEN_DEFAULT volatile uint32_t native_legacy_panel_off = 0;
HIDDEN_DEFAULT volatile uint32_t native_external_display_active = 0;
HIDDEN_DEFAULT volatile uint32_t sheng_system_sleeping = 0;
HIDDEN_DEFAULT volatile int native_gpu_addon_stage = 0;
HIDDEN_DEFAULT volatile int native_owner_root_accepted = 0;
HIDDEN_DEFAULT volatile dev_t native_owner_root_mount_device = 0;

HIDDEN_DEFAULT bool sheng_sched_has_active_gpu_render(void) {
    return false;
}

HIDDEN_DEFAULT void native_exit_trace(int pid, const char *name, int status) {
    (void)pid;
    (void)name;
    (void)status;
}
"""


def main():
    obj_dir = ROOT / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
    recipe = obj_dir / "bsd/DEVELOPMENT/kern_exit.o.json"
    record = json.loads(recipe.read_text().strip().rstrip(","))
    out = ROOT / "build/gts9wifi-stubs"
    out.mkdir(parents=True, exist_ok=True)
    src = out / "gts9wifi_stubs.c"
    obj = out / "gts9wifi_stubs.o"
    archive = out / "libGts9wifiStubs.a"
    src.write_text(STUB_SOURCE.lstrip())

    arguments = record["arguments"]
    command = []
    idx = 0
    while idx < len(arguments):
        val = arguments[idx]
        if val == record["file"]:
            command.append(str(src))
        elif val == "-o":
            command.extend(["-o", str(obj)])
            idx += 1
        elif val == "-Xclang" and idx + 1 < len(arguments) and arguments[idx + 1].startswith("-W"):
            idx += 1
        elif not val.startswith("-W"):
            command.append(val)
        idx += 1

    res = subprocess.run(command, cwd=record["directory"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (out / "compile.log").write_text(res.stdout)
    if res.returncode != 0:
        raise SystemExit(res.stdout[-3500:])

    check_object(obj.read_bytes(), "gts9wifi_stubs")
    archive.unlink(missing_ok=True)
    subprocess.run(["xcrun", "ar", "rcs", str(archive), str(obj)], check=True)

    # Force cached XNU object tree to re-run final ld + source-crypto POST seal
    # when libGts9wifiStubs.a updates, without recompiling any cached .o files.
    for rel in (
        "mach.development.bcm2837",
        "mach.development.bcm2837.unstripped",
        "mach.development.bcm2837.unstripped.noctf",
        "iokit/DEVELOPMENT/KernelConfigTables.cpo",
    ):
        (obj_dir / rel).unlink(missing_ok=True)

    print(f"Gts9wifiStubs: {TRIPLE} strong defaults archive built -> {archive}")


if __name__ == "__main__":
    main()
