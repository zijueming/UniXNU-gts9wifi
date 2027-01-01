# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage the sheng 26C5035r optional GOP interfaces in the device build directory."""
import hashlib
from pathlib import Path
import subprocess
import tempfile

# Public GopFramebuffer 9c23b508. Re-review both sides when changing the pin.
INPUTS = {
    'NativeHalfCodes.h': 'a7271b437deb79b1c5e2fc59e6d06a70ba07edca7155ba408222de978c48dcef',
    'NativeDpuBackend.h': 'c21c6e8642d2a8e20922363d818cc26f1e69acc84a5462383347d44b1d0abee8',
    'NativeLegacyDisplay.cpp': 'cc5c7439f72b527bc2c69c2be11471dfb9f0b8881352b3b4885e135a39c6d008',
}
OUTPUTS = {
    'NativeDpuBackend.h': 'b3aca771a29d7b314e35252cd18886cea7599eb58f38a3ed22f2ffc8520da221',
}
INCLUDES = ('X710Bands.h', 'ShengDpu9Motion.h', 'ShengDpu9Layers.inc', 'ShengDpu9Video.inc', 'ShengDpu9Planes.inc')
PATCHED = ('NativeLegacyDisplay.cpp',)


def stage_frontend(gop: Path, display: Path, dest: Path) -> None:
    """Use private copies so parallel builds and the shared driver remain independent."""
    source, board = gop.resolve(strict=True), display.resolve(strict=True)
    target = dest.resolve()
    if dest.is_symlink() or target.is_relative_to(source) or target.is_relative_to(board):
        raise ValueError('Expected a build directory separate from the display sources')
    target.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target, prefix='prepare-') as scratch:
        work = Path(scratch)
        for name, expected in INPUTS.items():
            data = (source / name).read_bytes()
            if hashlib.sha256(data).hexdigest() != expected:
                raise ValueError(f'{name} differs from GopFramebuffer 9c23b508. Check the sheng feed pin.')
            (work / name).write_bytes(data)
        subprocess.run(['patch', '-f', '-s', '-F', '0', '-p1', '-i', board / 'GopFramebuffer.patch'],
                       cwd=work, check=True, timeout=30)
        for name, expected in OUTPUTS.items():
            if hashlib.sha256((work / name).read_bytes()).hexdigest() != expected:
                raise ValueError(f'Unexpected sheng display patch result for {name}')
        intermediate = (work / 'NativeLegacyDisplay.cpp').read_bytes()
        if hashlib.sha256(intermediate).hexdigest() != '6ef46ad6360d8fb35af6aa142de38f9ef5220db15c3384c08be05576bb6e8f69':
            raise ValueError('Unexpected intermediate sheng display source')
        subprocess.run(['patch', '-f', '-s', '-F', '0', '-p1', '-i', board / 'X710Bands.patch'],
                       cwd=work, check=True, timeout=30)
        staged = (work / 'NativeLegacyDisplay.cpp').read_bytes()
        if hashlib.sha256(staged).hexdigest() != 'a4affa07383dd81eb03c99acf6bbed23637cd99e8eac3819b874af9556d0e54a':
            raise ValueError('Unexpected SM-X710 display instrumentation')
        patched_display = staged.decode()
        if 'if(native_legacy_direct[0]==0)return;' not in patched_display:
            raise ValueError('GOP console handoff guard missing')
        for name in INCLUDES:
            (work / name).write_bytes((board / name).read_bytes())
        for name in (*OUTPUTS, *PATCHED, *INCLUDES):
            (work / name).replace(target / name)
