"""Run on Linux with the DarwinBoot host tests and the original addon reader."""
import argparse
import json
import os
from pathlib import Path
import plistlib
import runpy
import subprocess
import tempfile
import tomllib

import build as b


def service_test(plist, args, both_active):
    job = plistlib.loads(plist)
    assert job['Label'] == b.LABEL and job['RunAtLoad'] is True
    assert job['KeepAlive'] == {'SuccessfulExit': False}
    shell, option, command = job['ProgramArguments']
    assert [shell, option] == ['/bin/sh', '-c']
    assert 'exec /usr/bin/caffeinate -d ;;' in command
    assert command.count('caffeinate') == 1 and 'pmset' not in command
    # Replace only the two absolute paths in the extracted job for this test.
    with tempfile.TemporaryDirectory() as tmp:
        for binary, body in {
            'sysctl': 'test "$*" = "-n kern.bootargs" || exit 3\n[ "$FAIL" != 1 ] || exit 4\nprintf "%s\\n" "$TEST_ARGS"',
            'caffeinate': 'printf "%s\\n" "$*"',
        }.items():
            path = Path(tmp) / binary
            path.write_text('#!/bin/sh\n' + body + '\n')
            path.chmod(0o755)
        command = command.replace('/usr/sbin/sysctl', tmp + '/sysctl').replace('/usr/bin/caffeinate', tmp + '/caffeinate')
        tag = next(t for t in args[0].split() if t.startswith('build-tag='))
        for cmdline, rc, result, fail in [
            (args[0], 0, '-d\n', '0'), (args[1], 0, '-d\n' if both_active else '', '0'), (args[2], 0, '', '0'),
            ('', 0, '', '0'), (tag+'0', 0, '', '0'), ('x'+tag, 0, '', '0'),
            (args[0], 1, '', '1'),
        ]:
            r = subprocess.run([shell, option, command], capture_output=True, text=True,
                               env=dict(os.environ, TEST_ARGS=cmdline, FAIL=fail))
            assert (r.returncode, r.stdout, r.stderr) == (rc, result, ''), r
    print('PASS launchd plist and 7 shell tests with mocked sysctl/caffeinate')


def verify(dest, source, loader, codec, bands=None):
    info = json.loads((dest / 'manifest.json').read_bytes())
    check = b.check
    check(b.sha((dest / info['boot_image']).read_bytes()) == info['boot_sha256'], 'image digest')
    check(b.sha((source/'payload.img').read_bytes()) == b.R10_FAT, 'base digest')
    extract = dest / 'readback/EFI/UniXNU'
    payload = extract / 'Payloads'
    old = json.loads((source/'m15g-r10_manifest.json').read_bytes())
    assert b.files(payload) == info['payload']
    trial = info['version'] == 'M16.14'
    id_first = trial and info['input_trial'] == 'id-only'
    touch_first = trial and info['input_trial'] == 'pointer'
    board = trial or info['version'] == 'M16.6'
    paired = board or info['version'] == 'M16.5'
    io_probe = paired or info['version'] == 'M16.4'
    assert (info['version'] == 'M16.3' or io_probe) == bool(bands)
    changed = {b.ADDON}
    if bands:
        changed.add(b.KERNEL)
        assert info['payload'][b.KERNEL] == json.loads((bands/'seal.json').read_text())['kernel_sha256']
        assert (payload/b.KERNEL).read_bytes() == (bands/b.KERNEL).read_bytes()
    assert {k for k in info['payload'] if info['payload'][k] != old['payload'][k]} == changed
    assert set(info['payload']) == set(old['payload'])
    reader = runpy.run_path(str(codec))['read']
    with tempfile.TemporaryDirectory() as tmp:
        before = Path(tmp)/'old.bin'
        b.run('mcopy', '-i', source/'payload.img', '::/EFI/UniXNU/Payloads/'+b.ADDON, before)
        after = reader(payload/b.ADDON)
        assert after[:-1] == reader(before) and len(after) == 365
        assert after[-1][:2] == (b.JOB, 0o644)
        print('PASS all 364 existing addon entries and modes unchanged, 1 added')
    new = tomllib.loads((extract/'unixnu.toml').read_text())
    expected_boot = {'default':'xnu', 'timeout':3}
    if id_first or touch_first:
        expected_boot.update(default='control' if touch_first else 'chip', rotate=10)
    assert new['boot'] == expected_boot and not new['kits']['autoload']
    extra = []
    if io_probe:
        if board:
            if trial and not (id_first or touch_first):extra=['chip']
            assert info['touch_id'] is None
            assert info['touch_hid_enabled'] is touch_first and info['x710_wifi_firmware_added'] is False
        else:
            extra = ['observe','identify']
        if info['touch_id'] is not None:
            assert 0 < info['touch_id'] < 65535
            extra.append('events')
        assert b'[x710 io2]' in (payload/b.KERNEL).read_bytes()
        assert (extract/'unixnu.toml').read_bytes() == (dest/'menu.toml').read_bytes()
        assert b.sha((dest/'menu.toml').read_bytes()) == info['menu_sha256']
        assert after[-1][2] == b.display_service(bands=True,io_probe=True,paired=paired,board=board,input_trial=trial)
        if paired:
            k = (payload/b.KERNEL).read_bytes()
            assert all(x in k for x in (b.PAIRED.encode(),b.COMBINED.encode(),b'[display xs1]',b'[display xs2]',b' gates1 '))
            if board:
                assert b.BOARD.encode() in k and b' board2 ' in k
                if trial:
                    assert info['input_trial'] in ('id-only','opt-in','pointer') and not info['pointer_tested'] and not info['keyboard_tested']
                    assert info['menu_sha256'] == (b.TOUCH_FIRST_MENU if touch_first else b.ID_FIRST_MENU if id_first else b.LAB_MENU)
                    assert all(x in k for x in (b.INPUT.encode(),b'[x710 input2]',b' pwr=%08x.%08x/%08x.%08x tries=%03x',b' init=%08x mid=%08x.%08x',b' touch=%02x',b'idtry=%u nack=%u',b'retries=%u',b' lines=%x%x%x%x check=%u fail=%x',b'SM-X710 Finger Pointer',b'SM-X710 Accessibility Shortcut'))
            assert info['default_args'] == new['entry'][0]['args']
    ids = ['chip','xnu'] if id_first else ['xnu','control',*extra,'reset','shutdown']
    if touch_first:
        ids = ['control','chip','xnu']
    assert [e['id'] for e in new['entry']] == ids
    actions = [] if (id_first or touch_first) else new['entry'][2+len(extra):]
    for entry in actions:
        assert entry['type'] == 'action' and entry['action'] == entry['id']
    lines = [e['args'] for e in new['entry'][:2]]
    assert info['version'] in ('M16.1','M16.2','M16.3','M16.4','M16.5','M16.6','M16.14')
    timing_test = info['version'] == 'M16.2'
    tags = ['X710M162','X710M162C'] if timing_test else [b.ON,b.OFF]
    if bands:
        live = (b.PAIRED,b.COMBINED) if paired else (b.COMBINED,b.BAND_TAGS[1])
        if board:
            live = (b.BOARD,b.INPUT) if trial else (b.BOARD,b.PAIRED)
        tags = (live if io_probe else b.BAND_TAGS) + ((b.INPUT,) if trial else b.IO_TAGS[:len(extra)])
        if id_first:
            tags = (b.INPUT,b.BOARD)
        elif touch_first:
            tags = (b.INPUT,b.INPUT,b.BOARD)
    for e, tag in zip(new['entry'], tags):
        assert e['type'] == 'xnu' and e['path'] == 'Payloads/kernel.macho' and e['initrd'] == 'Payloads/scratch-data.img'
        expected = old['default_args'].replace('build-tag=X710r10', 'log-power=1 build-tag='+tag)
        if timing_test:
            rate = 'vsync=60' if e['id'] == 'xnu' else 'vsync=120'
            expected = expected.replace(' vsync=120 ', ' ').replace(' build-tag=', ' '+rate+' build-tag=')
            assert rate in e['args'][-80:].split()
        if bands:
            option = 'xb=1' if e['id'] == 'xnu' else 'xb=2'
            if tag in (b.BOARD,b.PAIRED,b.COMBINED):
                option='xb=1 xi=1'
            if tag==b.INPUT:
                option='xb=1 xi=6' if e['id']=='chip' else 'xb=1 xi=5'
            if not trial and e['id'] in extra:
                option = 'xi='+str(extra.index(e['id'])+1)
                if e['id']=='events':
                    option += ' ti='+str(info['touch_id'])
            expected = expected.replace(' vsync-fixed=1 ', ' ').replace(' build-tag=', ' dpu-scanout=0 '+option+' build-tag=')
        assert e['args'] == expected
        assert len(e['args'].encode('ascii')) < 1000
    assert 'data-reset' not in str(new) and 'gpu-power=0' not in str(new)
    print('PASS desktop and selected diagnostics, distinct tags and no reset of Data')
    service_test(after[-1][2], [*lines,old['default_args']], timing_test or bool(bands))
    if trial and not id_first:
        service_test(after[-1][2], [new['entry'][2]['args'],lines[0],old['default_args']],True)
    elif extra:
        active = [e['args'] for e in new['entry'][2:-2]]
        service_test(after[-1][2], [active[0],active[1],old['default_args']], True)
        if len(active)==3:
            service_test(after[-1][2], [active[2],lines[0],old['default_args']], True)
    env = dict(os.environ, LD_PRELOAD=subprocess.check_output(['gcc','-print-file-name=libubsan.so'],text=True).strip())
    for kind, name in [('kernel-parser','kernel.macho'),('adt-window','kernel.macho.adt'),('packed-ramdisk','scratch-data.img')]:
        subprocess.run(['python3', loader/'Test'/('run-test-'+kind+'.py'), payload/name], check=True,env=env)
    print('PASS DarwinBoot tests, unchanged ADT, trust cache, VROOT and Data seed')


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('tests require assertions')
    p = argparse.ArgumentParser()
    for arg in ('dest','source','loader','codec'):
        p.add_argument(arg,type=Path)
    p.add_argument('--bands', type=Path)
    verify(**vars(p.parse_args()))
