"""SM-X710 M16 display and optional board diagnostics repack of a verified r10 boot image. No device I/O."""
import argparse
import concurrent.futures
import gzip
import hashlib
import json
import os
from pathlib import Path
import plistlib
import struct
import subprocess
import tempfile
import tomllib
import uuid
import zlib

R10 = '2aee770f9c671972d0091bd42e887f3b00bdf7b98c66a87db549c478827779d8'
R10_FAT = '03be80d01e4b89aff77012acb8113bdee7b807f84425a4dc8dc7e682501eb744'
R10_MENU = '97d8dee9b5574259f219092dbd8adfd152fb583224d3ee9879d03893696da2b1'
TIANO = '410ad7bf1c08e7e9c1c3b8baac06e9bb3e75ee749872d23c7fe307d72b6f2567'
ORIGIN = 'ff2afba066a5f05c8358d262a0f47c84e60f8245'
CHUNK, COUNT, PREFIX = 1 << 20, 256, 496 + 0x300000
HEAD = struct.Struct('<8sQII')
ENTRY = struct.Struct('<II')
ADDON = 'kernel.macho.gpuaddon'
LABEL = 'org.unixnu.x710.display-awake'
JOB = 'Library/LaunchDaemons/' + LABEL + '.plist'
ON, OFF = 'X710M161', 'X710M16B'
BAND_TAGS = ('X710M163A', 'X710M163B')
COMBINED = 'X710M164'
PAIRED = 'X710M165'
BOARD = 'X710M166'
INPUT = 'X710M1615'
LAB_MENU = '31294cc20f9b550ad7d8b11d03ebf7ddfd35b2f4fca33a19e07419ba7721e40a'
ID_FIRST_MENU = '8ac1ec2897a549536829ea2a404f54f6715025ffdcd83db4d528c48f0c2d1def'
TOUCH_FIRST_MENU = '6a491422aa8773c6fe66780bb49f2d081b2a03a291106c3d5281608bae75ae17'
IO_TAGS = ('X710IOP', 'X710IOI', 'X710IOE')
KERNEL = 'kernel.macho'
IMAGE = 'Mu-gts9wifi-M16.1-display-boot.img'
ENV = dict(os.environ, TZ='UTC', SOURCE_DATE_EPOCH='315532800', MTOOLS_SKIP_CHECK='1', LC_ALL='C')


def check(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def run(*args):
    subprocess.run(list(map(str, args)), check=True, env=ENV, stdout=subprocess.DEVNULL)


def pad(data, alignment=8):
    return data + bytes(-len(data) % alignment)


def display_service(timing_test=False, bands=False, io_probe=False, paired=False, board=False, input_trial=False):
    check(not input_trial or board, 'input trial requires board profile')
    check(not board or paired, "board inventory needs paired mode")
    check(not paired or (bands and io_probe), 'paired requires combined profile')
    # Data survives boot selection. Only our exact tag may hold the assertion.
    # An intentional exit on rollback/control must not cause a launchd retry.
    match = '*" build-tag=X710M162 "*|*" build-tag=X710M162C "*' if timing_test else f'*" build-tag={ON} "*'
    if bands:
        tags = (PAIRED,COMBINED)+IO_TAGS if paired else BAND_TAGS + ((COMBINED,)+IO_TAGS if io_probe else ())
        if board:
            tags = (BOARD,INPUT) if input_trial else (BOARD,PAIRED)
        match = '|'.join(f'*" build-tag={tag} "*' for tag in tags)
    command = (
        'args=$(/usr/sbin/sysctl -n kern.bootargs) || exit 1\n'
        'case " $args " in\n'
        f'  {match}) exec /usr/bin/caffeinate -d ;;\n'
        '  *) exit 0 ;;\n'
        'esac\n'
    )
    return plistlib.dumps(dict(Label=LABEL, ProgramArguments=['/bin/sh', '-c', command],
                                RunAtLoad=True, KeepAlive=dict(SuccessfulExit=False),
                                ThrottleInterval=15))


def add_service(blob, timing_test=False, bands=False, io_probe=False, paired=False, board=False, input_trial=False):
    magic, count, flags, total = struct.unpack_from('<8sIIQ', blob)
    check((magic, count, flags, total) == (b'NGPUADD2', 364, 0, len(blob)), 'addon header')
    name, body = JOB.encode() + b'\0', display_service(timing_test, bands, io_probe, paired, board, input_trial)
    check(len(name) <= 160 and name not in blob, 'job path')
    compressed = zlib.compress(body, 9)
    record = struct.pack('<IIQQ', len(name), 0o644, len(body), len(compressed))
    record += pad(name) + pad(compressed)
    return struct.pack('<8sIIQ', magic, count + 1, flags, total + len(record)) + blob[24:] + record


def menu_from(old, timing_test=False, bands=False, io_probe=False, touch_id=None, paired=False, board=False, input_trial=False):
    check(not input_trial or board, 'input trial requires board profile')
    check(not board or paired, "board inventory needs paired mode")
    check(not board or touch_id is None, 'board profile forbids active touch tests')
    check(not paired or io_probe, 'paired requires combined profile')
    check(not io_probe or bands, 'I/O diagnostics require the M16.3 baseline')
    check(touch_id is None or (io_probe and 0 < touch_id < 0xffff), 'invalid touch ID')
    check(not (timing_test and bands), 'choose a single display experiment')
    check(sha(old) == R10_MENU, 'source menu')
    before = tomllib.loads(old.decode())
    base = before['entry'][0]
    check(before['boot']['default'] == base['id'] == 'xnu', 'source default')
    args = base['args'].split()
    check(len(base['args']) == 972 and args[-2:] == ['build-tag=X710r10', 'log-reserve=1024'], 'source tail')
    require = {'gpu-power=9', 'gpu-metal=1', 'gpu-addon=1', 'fb-gpu=1', 'fb-half=2',
               'ethernet=1', 'data-persist=2', 'native-ufs-wb=0', 'vc-text=0', 'platform-sleep=0',
               'exec-env=WindowServer:CA_DISABLE_FRAMEBUFFER_COMPRESSION=1,CA_FORCE_FP16_FRAMEBUFFER=1'}
    check(require <= set(args), 'graphics path')
    menu = 'version = 1\n[boot]\ntimeout = 3\ndefault = "xnu"\n[kits]\nautoload = false\n'
    entries = [('xnu', 'M16.1 Desktop - keep display awake', ON),
               ('control', 'M16.1 Control - normal display idle policy', OFF)]
    if timing_test:
        entries = [('xnu', 'M16.2 A - desktop timing 60 Hz', 'X710M162'),
                   ('control', 'M16.2 B - desktop timing 120 Hz', 'X710M162C')]
    if bands:
        entries = [('xnu', 'M16.3 A - live desktop band probes', BAND_TAGS[0]),
                   ('control', 'M16.3 B - one 10s static color grid', BAND_TAGS[1])]
    if io_probe:
        entries[0] = ('xnu', 'M16.4 - GPU sync + Wi-Fi BT and touch checks', COMBINED)
        if paired:
            entries[:2] = [('xnu', 'M16.5 A - GPU sync and paired writes', PAIRED),
                           ('control', 'M16.5 B - M16.4 single pixel writes', COMBINED)]
        if board:
            entries[:2] = [('xnu', 'M16.6 - STM and Wi-Fi resource check', BOARD),
                           ('control', 'M16.5 settings - same kernel', PAIRED)]
            if input_trial:
                entries[1]=('control','M16.15 TOUCH - calibrate two corners',INPUT)
                entries.append(('chip','M16.15 CHECK - STM ID only, no clicks',INPUT))
        else:
            entries += [('observe', 'X710 - inspect touch and PCIe (read only)', IO_TAGS[0]),
                        ('identify', 'X710 - read STM ID and inspect PCIe', IO_TAGS[1])]
            if touch_id is not None:
                entries.append(('events', 'X710 - 15s touch counters and PCIe', IO_TAGS[2]))
    for key, title, tag in entries:
        tokens = args[:-2] + ['log-power=1', 'build-tag=' + tag, args[-1]]
        if timing_test:
            # Keep the software rate in the diagnostic log's final 80 bytes.
            tokens.remove('vsync=120')
            tokens.insert(-2, 'vsync=60' if key == 'xnu' else 'vsync=120')
        if bands:
            # NativeLegacyDisplay defaults locked to 1. Keep the same software cadence.
            tokens.remove('vsync-fixed=1')
            if tag==INPUT:
                tokens[-2:-2] = ['dpu-scanout=0','xb=1','xi=6' if key=='chip' else 'xi=5']
            elif tag in (COMBINED,PAIRED,BOARD):
                tokens[-2:-2] = ['dpu-scanout=0','xb=1','xi=1']
            elif tag in IO_TAGS:
                tokens[-2:-2] = ['dpu-scanout=0', 'xi='+str(1+IO_TAGS.index(tag))]
                if key == 'events':
                    tokens.insert(-2, 'ti='+str(touch_id))
            else:
                tokens[-2:-2] = ['dpu-scanout=0', 'xb=1' if key == 'xnu' else 'xb=2']
        line = ' '.join(tokens)
        keys = {a.split('=')[0] for a in tokens}
        check(len(line.encode('ascii')) < 1000 and len(tokens) == len(keys), 'argument bounds')
        check(not keys.intersection({'data-reset', 'x710-ram-data', 'autoreset', 'bluetooth', 'wifi'}), 'unsafe option')
        menu += f'[[entry]]\nid = "{key}"\ntitle = "{title}"\ntype = "xnu"\n'
        menu += f'path = "{base["path"]}"\ninitrd = "{base["initrd"]}"\nargs = "{line}"\n'
    for key, title in [('reset', 'Restart'), ('shutdown', 'Power off')]:
        menu += f'[[entry]]\nid = "{key}"\ntitle = "{title}"\ntype = "action"\naction = "{key}"\n'
    return menu.encode('ascii')


def _trial_menu(raw, touch):
    """Keep complete lab entries, omitting the actions and optionally the pointer test."""
    check(sha(raw) == LAB_MENU, 'expected exact M16.15 lab template')
    lab = tomllib.loads(raw.decode('ascii'))
    sep = b'[[entry]]\n'
    header, observer, control, chip, _, _ = raw.split(sep)
    # Set rotation later than the timeout to avoid misleading highlights
    # on machines where UEFI reports no physical keyboard.
    ids = ['control','chip','xnu'] if touch else ['chip','xnu']
    header = header.replace(b'default = "xnu"', f'default = "{ids[0]}"\nrotate = 10'.encode('ascii'))
    out = sep.join((header, control, chip, observer) if touch else (header, chip, observer))
    menu = tomllib.loads(out.decode('ascii'))
    entries = {e['id']:e for e in lab['entry']}
    expected = dict(lab, boot=dict(default=ids[0], timeout=3, rotate=10), entry=[entries[i] for i in ids])
    check(menu == expected and [e['id'] for e in menu['entry']] == ids, 'trial menu drift')
    check(sha(out) == (TOUCH_FIRST_MENU if touch else ID_FIRST_MENU) and
          (b'xi=5' in out) == touch and b'data-reset' not in out, 'trial release content')
    return out


def id_first_menu(raw):
    return _trial_menu(raw, False)


def touch_first_menu(raw):
    return _trial_menu(raw, True)


def unpack_boot(boot):
    check(boot[:8] == b'ANDROID!' and len(boot) % 4096 == 0 and len(boot) <= 96 * CHUNK, 'boot size')
    length, ramdisk, _, h = struct.unpack_from('<4I', boot, 8)
    check(h == 1584 and ramdisk == 0 and struct.unpack_from('<I', boot, 40)[0] == 4, 'boot v4')
    check(not any(boot[4096+length:]) and not any(boot[1580:1584]), 'padding')
    decoder = zlib.decompressobj(31)
    raw = decoder.decompress(boot[4096:4096+length])
    dtb = decoder.unused_data
    check(decoder.eof and struct.unpack_from('>II', dtb) == (0xd00dfeed, len(dtb)), 'DTB')
    check(struct.unpack_from('<Q', raw, 16)[0] == len(raw), 'shim length')
    return boot[:4096], raw[:PREFIX], raw[PREFIX:], dtb


def split_chunks(data):
    check(HEAD.unpack_from(data) == (b'UNXNFAT1', CHUNK * COUNT, CHUNK, COUNT), 'FAT geometry')
    start = HEAD.size + COUNT * ENTRY.size
    chunks = []
    for i in range(COUNT):
        off, n = ENTRY.unpack_from(data, HEAD.size + i * ENTRY.size)
        check(off == start and 8 <= n <= len(data) - off, f'chunk bounds {i}')
        chunks.append(data[off:off+n])
        start = (off+n+7) & ~7
        check(not any(data[off+n:start]), 'chunk padding')
    check(len(data) == ((start+4095) & ~4095) and not any(data[start:]), 'container padding')
    return chunks


def convert(tiano, data, compress):
    with tempfile.TemporaryDirectory() as name:
        src, dst = Path(name)/'src', Path(name)/'dst'
        src.write_bytes(data)
        run(tiano, '-e' if compress else '-d', '--uefi', '-q', '-o', dst, src)
        result = dst.read_bytes()
        check(compress or len(result) == CHUNK, 'chunk expansion')
        return result


def assemble(chunks):
    check(len(chunks) == COUNT, 'chunk count')
    out = bytearray(HEAD.pack(b'UNXNFAT1', CHUNK*COUNT, CHUNK, COUNT) + bytes(COUNT*ENTRY.size))
    for i, data in enumerate(chunks):
        ENTRY.pack_into(out, HEAD.size + i*ENTRY.size, len(out), len(data))
        out.extend(pad(data))
    check(len(out) <= 0x07c00000, 'relocation limit')
    return pad(bytes(out), 4096)


def files(root):
    return {f.relative_to(root).as_posix(): sha(f.read_bytes()) for f in root.rglob('*') if f.is_file()}


def bands_kernel(stage, payload, io_probe=False, paired=False, board=False, input_trial=False):
    """Require a prepared, sealed kernel with the selected probes and matching Stage 6 metadata."""
    check(not input_trial or board, 'input trial requires board profile')
    k = (stage / KERNEL).read_bytes()
    sealed = json.loads((stage / 'seal.json').read_text())
    ci = json.loads((stage / 'payload.json').read_text())
    inputs = json.loads((stage / 'inputs.json').read_text())
    digest = sha(k)
    check(digest == sealed['kernel_sha256'] and digest != ci['kernel_sha256'], 'expected post-staging kernel')
    check(struct.unpack_from('<4I', k) == (0xfeedfacf, 0x100000c, 0xc0000002, 12), 'arm64e kernel collection')
    check(all(marker in k for marker in (b'[display xb1]', b'X710M163A', b'X710M163B', b'x710-ram-data')),
          'missing M16.3 kernel probes')
    if io_probe:
        check(all(v in k for v in (b'[x710 io2]',b'[display xs1]',COMBINED.encode())), 'kernel lacks SM-X710 touch and PCIe diagnostics')
    if paired:
        check(io_probe and PAIRED.encode() in k and b'[display xs2]' in k and b' gates1 ' in k, 'missing paired write path')
    if board:
        check(paired and BOARD.encode() in k and b' board2 ' in k,'missing board inventory')
    if input_trial:
        check(all(x in k for x in (INPUT.encode(),b'[x710 input2]',b' pwr=%08x.%08x/%08x.%08x tries=%03x',b' init=%08x mid=%08x.%08x',b' touch=%02x',b'idtry=%u nack=%u',b'retries=%u',b' lines=%x%x%x%x check=%u fail=%x',b'SM-X710 Finger Pointer',b'SM-X710 Accessibility Shortcut')), 'missing trial input')
    for key, name in [('data_ramdisk', 'scratch-data.img'), ('trust_cache', KERNEL+'.trustcache'),
                      ('gpu_addon', ADDON)]:
        check(sha((payload/name).read_bytes()) == ci[key+'_sha256'], 'review changed CI payload: '+name)
    uid = str(uuid.UUID(inputs['data_volume_uuid'])).upper().encode()
    old = (payload/KERNEL).read_bytes()
    check(uid in k and uid in old and digest != sha(old), 'incompatible Data UUID or stale kernel')
    return k


def build(source, tiano, dest, timing_test=False, bands=None, io_probe=False, touch_id=None, paired=False, board=False, input_trial=False, id_first=False, touch_first=False):
    check(not (id_first and touch_first), 'choose only one trial menu')
    check(not (id_first or touch_first) or input_trial, 'release menus require --input-trial')
    check(not input_trial or board, 'input trial requires board profile')
    check(not board or paired, "--board requires --paired")
    check(not board or touch_id is None, 'board profile forbids active touch tests')
    check(not paired or io_probe, '--paired requires --io-stage')
    check(not io_probe or bands, 'missing prepared I/O build')
    check(not (timing_test and bands), 'choose a single experiment')
    check(touch_id is None or (io_probe and 0 < touch_id < 0xffff), 'invalid touch ID')
    boot = source.read_bytes()
    check(sha(boot) == R10 and sha(tiano.read_bytes()) == TIANO, 'input digest')
    version = 'M16.3' if bands else ('M16.2' if timing_test else 'M16.1')
    if io_probe:
        version = 'M16.6' if board else ('M16.5' if paired else 'M16.4')
    if input_trial:
        version = 'M16.15'
    header, shim, packed, dtb = unpack_boot(boot)
    original = split_chunks(packed)
    dest.mkdir(exist_ok=False, parents=True)
    fat = dest / 'payload.img'
    with concurrent.futures.ThreadPoolExecutor(max_workers=6) as pool:
        with fat.open('xb') as f:
            for block in pool.map(lambda x: convert(tiano, x, False), original):
                f.write(block)
        check(sha(fat.read_bytes()) == R10_FAT, 'original FAT digest')
        print('PASS r10 boot, Tiano, 256 chunks and FAT', flush=True)
        root = dest / 'tree'
        root.mkdir()
        run('mcopy', '-s', '-i', fat, '::/EFI', root)
        directory = root / 'EFI/UniXNU'
        payload = directory / 'Payloads'
        before = files(root)
        allowed = {'EFI/UniXNU/unixnu.toml', 'EFI/UniXNU/Payloads/'+ADDON}
        menu = menu_from((directory/'unixnu.toml').read_bytes(), timing_test, bool(bands), io_probe, touch_id, paired, board, input_trial)
        if id_first:
            menu = id_first_menu(menu)
        elif touch_first:
            menu = touch_first_menu(menu)
        if bands:
            (payload/KERNEL).write_bytes(bands_kernel(bands, payload, io_probe, paired, board, input_trial))
            allowed.add('EFI/UniXNU/Payloads/'+KERNEL)
        (dest/'menu.toml').write_bytes(menu)
        (directory/'unixnu.toml').write_bytes(menu)
        addon = payload / ADDON
        addon.write_bytes(add_service(addon.read_bytes(), timing_test, bool(bands), io_probe, paired, board, input_trial))
        # Replace the scratch FAT entirely. mcopy -o leaves the old compressed
        # addon and stale boot arguments in unallocated clusters.
        for path in root.rglob('*'):
            os.utime(path, (315532800,)*2)
        fat.unlink()
        run('mformat', '-C', '-F', '-T', COUNT*2048, '-v', 'X710MACOS', '-N', '53484e47', '-i', fat, '::')
        run('mcopy', '-s', '-Q', '-m', '-i', fat, root/'EFI', '::/')
        rebuilt = fat.read_bytes()
        check(b'data-reset=1' not in rebuilt and b'build-tag=X710r10' not in rebuilt, 'old menu remains')
        del rebuilt
        after = files(root)
        check(before.keys() == after.keys() and {k for k in before if before[k] != after[k]} ==
              allowed, 'unexpected changes')
        rb = dest / 'readback'
        rb.mkdir()
        run('mcopy', '-i', fat, '-s', '::/EFI', rb)
        check(files(rb) == after, 'FAT round trip')
        print('PASS changed files', sorted(allowed), flush=True)
        def chunk_at(i):
            with fat.open('rb') as f:
                f.seek(i*CHUNK)
                return f.read(CHUNK)
        def replace(i):
            raw = chunk_at(i)
            if convert(tiano, original[i], False) == raw:
                return original[i]
            return convert(tiano, raw, True)
        chunks = list(pool.map(replace, range(COUNT)))
        new = assemble(chunks)
        raw = bytearray(shim + new)
        struct.pack_into('<Q', raw, 16, len(raw))
        stream = gzip.compress(raw, compresslevel=6, mtime=0) + dtb
        h = bytearray(header)
        struct.pack_into('<I', h, 8, len(stream))
        img = dest / (IMAGE.replace('M16.1-display', 'M16.2-timing-test') if timing_test else IMAGE)
        if bands:
            img = dest / IMAGE.replace('M16.1-display', 'M16.3-bands')
        if io_probe:
            img = dest / IMAGE.replace('M16.1-display', version+'-combined')
        img.write_bytes(bytes(h) + pad(stream, 4096))
        h2, s2, p2, d2 = unpack_boot(img.read_bytes())
        check(h2[:8]+h2[12:] == header[:8]+header[12:] and s2[:16]+s2[24:] == shim[:16]+shim[24:]
              and d2 == dtb, 'firmware drift')
        def verify(item):
            i, chunk = item
            check(convert(tiano, chunk, False) == chunk_at(i), f'final chunk {i}')
        list(pool.map(verify, enumerate(split_chunks(p2))))
    config = tomllib.loads(menu.decode('ascii'))
    defaults = [e for e in config['entry'] if e['id'] == config['boot']['default']]
    check(len(defaults) == 1 and defaults[0]['type'] == 'xnu', 'invalid default entry')
    info = dict(version=version, base_commit=ORIGIN, source_boot_sha256=R10, boot_image=img.name,
                boot_bytes=img.stat().st_size, boot_sha256=sha(img.read_bytes()), dtb_sha256=sha(dtb),
                fat_sha256=sha(fat.read_bytes()), menu_sha256=sha(menu), payload=files(payload),
                chunks_verified=COUNT, changed_chunks=sum(a != b for a,b in zip(original,chunks)),
                default_args=defaults[0]['args'], hardware_tested=False)
    if io_probe:
        info.update(touch_id=touch_id, x710_wifi_firmware_added=False, touch_hid_enabled=touch_first)
    if input_trial:
        info.update(input_trial='pointer' if touch_first else 'id-only' if id_first else 'opt-in',pointer_tested=False,keyboard_tested=False)
    (dest/'manifest.json').write_text(json.dumps(info, indent=2)+'\n')
    print('PASS 256/256', info['version'], info['boot_sha256'], info['boot_bytes'])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('source', 'tiano', 'dest'):
        parser.add_argument(arg, type=Path)
    profile = parser.add_mutually_exclusive_group()
    profile.add_argument('--bands', type=Path, help='prepared M16.3 kernel stage directory')
    profile.add_argument('--timing-test', action='store_true', help='M16.2 software cadence comparison')
    profile.add_argument('--io-stage', type=Path, help='prepared M16-io kernel stage directory')
    parser.add_argument('--touch-id', type=lambda s:int(s,0), help='previously measured STM ID for the optional event test')
    parser.add_argument('--paired', action='store_true', help='M16.5 A/B for aligned 64-bit framebuffer writes')
    parser.add_argument('--board', action='store_true', help='M16.6 read-only SM-X710 resource check')
    parser.add_argument('--input-trial',action='store_true',help='M16.15 laboratory template with separate input and ID tests')
    release = parser.add_mutually_exclusive_group()
    release.add_argument('--touch-first',action='store_true',help='publish the pointer trial, ID check and M16.6 observer')
    release.add_argument('--id-first',action='store_true',help='publish only the default STM ID check and M16.6 observer')
    options = parser.parse_args()
    build(options.source, options.tiano, options.dest, options.timing_test,
          options.io_stage or options.bands, bool(options.io_stage), options.touch_id, options.paired, options.board, options.input_trial, options.id_first, options.touch_first)
