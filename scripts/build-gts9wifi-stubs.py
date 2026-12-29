#!/usr/bin/env python3
"""Build hidden strong default board hooks for Stage 5 SM-X710 (gts9wifi) arm64e kernel link.

Hidden visibility (N_PEXT) prevents ld64/-fixup_chains from emitting runtime weak-bind
entries in LC_DYLD_CHAINED_FIXUPS (which XnuPrelink kc_image.py rejects), while
unixnu_kernel_stack_shift remains a strong external symbol for XnuPrelink reviewed_sites().
"""
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path.cwd().resolve()
sys.path.insert(0, str(ROOT / "scripts"))
from kernel_target import TRIPLE, check_object  # noqa: E402

EXPLICIT_SYMBOLS = {
    "_unixnu_kernel_stack_shift",
    "_PE_builtin_boot_args",
    "_unixnu_dt_property_fallback",
    "_arm64_platform_sleep_hook",
    "_arm64_platform_idle_enter_hook",
    "_arm64_platform_idle_resume_hook",
    "_native_legacy_panel_off",
    "_native_external_display_active",
    "_sheng_system_sleeping",
    "_native_gpu_addon_stage",
    "_native_owner_root_accepted",
    "_native_owner_root_mount_device",
    "_sheng_sched_has_active_gpu_render",
    "_native_exit_trace",
}

LINKER_SYNTHESIZED = {
    "__mh_execute_header",
    "___dso_handle",
    "dyld_stub_binder",
}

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


def scan_unresolved_symbols(obj_dir: Path, self_archive: Path) -> list[str]:
    """Find any remaining undefined external/weak_import symbols across XNU objects + archives."""
    filelist = obj_dir / "link.filelist"
    inputs: list[str] = []
    if filelist.is_file():
        for raw in filelist.read_text().splitlines():
            line = raw.strip()
            if not line:
                continue
            p = Path(line) if Path(line).is_absolute() else (obj_dir / line)
            if p.is_file():
                inputs.append(str(p))
    if not inputs:
        inputs = [str(p) for p in obj_dir.rglob("*") if p.suffix in (".o", ".cpo")]

    build_dir = ROOT / "build"
    if build_dir.is_dir():
        for a in build_dir.rglob("*.a"):
            if a.resolve() != self_archive.resolve():
                inputs.append(str(a))

    try:
        sdk = subprocess.check_output(
            ["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], text=True
        ).strip()
        fh = Path(sdk) / "usr/local/lib/kernel/libfirehose_kernel.a"
        if fh.is_file():
            inputs.append(str(fh))
    except Exception:
        pass

    defined: set[str] = set()
    undefined: set[str] = set()
    batch = 150
    for idx in range(0, len(inputs), batch):
        chunk = inputs[idx : idx + batch]
        d_res = subprocess.run(
            ["xcrun", "nm", "-gUj", *chunk],
            capture_output=True,
            text=True,
            check=False,
        )
        for line in d_res.stdout.splitlines():
            sym = line.strip()
            if sym.startswith("_") and " " not in sym and not sym.endswith(":"):
                defined.add(sym)

        u_res = subprocess.run(
            ["xcrun", "nm", "-guj", *chunk],
            capture_output=True,
            text=True,
            check=False,
        )
        for line in u_res.stdout.splitlines():
            sym = line.strip()
            if sym.startswith("_") and " " not in sym and not sym.endswith(":"):
                undefined.add(sym)

    missing = []
    for sym in sorted(undefined - defined - EXPLICIT_SYMBOLS - LINKER_SYNTHESIZED):
        if "$" in sym:
            continue
        if re.fullmatch(r"_[A-Za-z_][A-Za-z0-9_]*", sym):
            missing.append(sym)
    return missing


def classify_symbol_is_func(c_name: str) -> bool:
    """Inspect patched XNU headers/sources to check if weak_import symbol is a function."""
    xnu_work = ROOT / ".cache/xnu-work"
    if not xnu_work.is_dir():
        return True
    pat = re.compile(rf"\bextern\b[^;]*\b{re.escape(c_name)}\s*\(")
    for sub in ("bsd", "osfmk", "iokit", "pexpert", "libkern", "security"):
        d = xnu_work / sub
        if not d.is_dir():
            continue
        res = subprocess.run(
            ["grep", "-R", "-l", "--", c_name, str(d)],
            capture_output=True,
            text=True,
            check=False,
        )
        for fp in res.stdout.splitlines():
            try:
                txt = Path(fp).read_text(errors="replace")
            except OSError:
                continue
            if pat.search(txt):
                return True
    return False


def main():
    obj_dir = ROOT / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
    recipe = obj_dir / "bsd/DEVELOPMENT/kern_exit.o.json"
    record = json.loads(recipe.read_text().strip().rstrip(","))
    out = ROOT / "build/gts9wifi-stubs"
    out.mkdir(parents=True, exist_ok=True)
    src = out / "gts9wifi_stubs.c"
    obj = out / "gts9wifi_stubs.o"
    archive = out / "libGts9wifiStubs.a"

    extra_missing = scan_unresolved_symbols(obj_dir, archive)
    extra_lines = []
    if extra_missing:
        print(f"Gts9wifiStubs: auto-stubbing {len(extra_missing)} unresolved symbols: {extra_missing}")
        for sym in extra_missing:
            c_name = sym[1:]
            if classify_symbol_is_func(c_name):
                extra_lines.append(f"HIDDEN_DEFAULT long {c_name}(void) {{ return 0; }}")
            else:
                extra_lines.append(f"HIDDEN_DEFAULT long {c_name} = 0;")
    else:
        print("Gts9wifiStubs: 0 additional unresolved external/weak_import symbols found")

    full_source = STUB_SOURCE.lstrip()
    if extra_lines:
        full_source += "\n/* Auto-discovered weak_import defaults */\n" + "\n".join(extra_lines) + "\n"
    src.write_text(full_source)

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

    print(f"Gts9wifiStubs: {TRIPLE} hidden strong defaults archive built -> {archive}")


if __name__ == "__main__":
    main()
