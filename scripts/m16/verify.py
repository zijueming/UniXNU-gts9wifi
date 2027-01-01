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


def service_test(plist, args, timing_test):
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
        for cmdline, rc, result, fail in [
            (args[0], 0, '-d\n', '0'), (args[1], 0, '-d\n' if timing_test else '', '0'), (args[2], 0, '', '0'),
            ('', 0, '', '0'), ('build-tag=X710M1620' if timing_test else 'build-tag=X710M1610', 0, '', '0'), ('xbuild-tag=X710M161', 0, '', '0'),
            (args[0], 1, '', '1'),
        ]:
            r = subprocess.run([shell, option, command], capture_output=True, text=True,
                               env=dict(os.environ, TEST_ARGS=cmdline, FAIL=fail))
            assert (r.returncode, r.stdout, r.stderr) == (rc, result, ''), r
    print('PASS launchd plist and 7 shell tests with mocked sysctl/caffeinate')


def verify(dest, source, loader, codec):
    info = json.loads((dest / 'manifest.json').read_bytes())
    check = b.check
    check(b.sha((dest / info['boot_image']).read_bytes()) == info['boot_sha256'], 'image digest')
    check(b.sha((source/'payload.img').read_bytes()) == b.R10_FAT, 'base digest')
    extract = dest / 'readback/EFI/UniXNU'
    payload = extract / 'Payloads'
    old = json.loads((source/'m15g-r10_manifest.json').read_bytes())
    assert b.files(payload) == info['payload']
    assert {k for k in info['payload'] if info['payload'][k] != old['payload'][k]} == {b.ADDON}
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
    assert new['boot'] == {'default':'xnu', 'timeout':3} and not new['kits']['autoload']
    assert [e['id'] for e in new['entry']] == ['xnu','control','reset','shutdown']
    for entry in new['entry'][2:]:
        assert entry['type'] == 'action' and entry['action'] == entry['id']
    lines = [e['args'] for e in new['entry'][:2]]
    assert info['version'] in ('M16.1','M16.2')
    timing_test = info['version'] == 'M16.2'
    tags = ['X710M162','X710M162C'] if timing_test else [b.ON,b.OFF]
    for e, tag in zip(new['entry'], tags):
        assert e['type'] == 'xnu' and e['path'] == 'Payloads/kernel.macho' and e['initrd'] == 'Payloads/scratch-data.img'
        expected = old['default_args'].replace('build-tag=X710r10', 'log-power=1 build-tag='+tag)
        if timing_test:
            rate = 'vsync=60' if e['id'] == 'xnu' else 'vsync=120'
            expected = expected.replace(' vsync=120 ', ' ').replace(' build-tag=', ' '+rate+' build-tag=')
            assert rate in e['args'][-80:].split()
        assert e['args'] == expected
        assert len(e['args'].encode('ascii')) < 1000
    assert 'data-reset' not in str(new) and 'gpu-power=0' not in str(new)
    print('PASS both desktop entries, different tags, same GPU settings, no reset of Data')
    service_test(after[-1][2], [*lines,old['default_args']], timing_test)
    env = dict(os.environ, LD_PRELOAD=subprocess.check_output(['gcc','-print-file-name=libubsan.so'],text=True).strip())
    for kind, name in [('kernel-parser','kernel.macho'),('adt-window','kernel.macho.adt'),('packed-ramdisk','scratch-data.img')]:
        subprocess.run(['python3', loader/'Test'/('run-test-'+kind+'.py'), payload/name], check=True,env=env)
    print('PASS DarwinBoot tests, unchanged kernel, ADT, trust cache, VROOT and Data seed')


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('tests require assertions')
    p = argparse.ArgumentParser()
    for arg in ('dest','source','loader','codec'):
        p.add_argument(arg,type=Path)
    verify(**vars(p.parse_args()))
