"""Check an offline, unmodified gts9wifi vendor/firmware/qca6490 directory.
Only inspect the eleven pinned non-personal files. Never select a board file here.
"""
import argparse
import hashlib
import json
from pathlib import Path

PINS = Path(__file__).with_name('qca6490.json')
NAMES = {'amss20.bin','m3.bin','regdb.bin'} | {
    'bdwlan'+g+'.elf'+v for g in ('','g') for v in ('','1','2','10')}


def check(directory):
    manifest = json.loads(PINS.read_text(encoding='ascii'))
    if set(manifest) != NAMES:
        raise ValueError('review vendor file list')
    total = 0
    for name, spec in manifest.items():
        item = directory/name
        if not item.is_file() or item.is_symlink() or item.stat().st_size != spec['bytes']:
            raise ValueError('missing or different size: '+name)
        with item.open('rb') as fp:
            if fp.read(8) != bytes.fromhex(spec['prefix']):
                raise ValueError('unexpected file header: '+name)
            fp.seek(0)
            if hashlib.file_digest(fp,'sha256').hexdigest() != spec['sha256']:
                raise ValueError('unexpected firmware, review this stock build: '+name)
        total += spec['bytes']
    return dict(verified=len(manifest),total_bytes=total,board_variants=8,selected_bdf=None,
                pci_id_measured=None,firmware_loaded=False,radio_verified=False)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('directory',type=Path)
    print(json.dumps(check(p.parse_args().directory),indent=2))
