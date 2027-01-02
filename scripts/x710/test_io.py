"""Exercise the board probe and SHLOG hooks on a Linux host. No device or network access."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
PKG=ROOT/'package'
sys.path.insert(0,str(ROOT/'scripts/m16'))
import analyze
import build
import verify
from test_bands import capture,extract


def require_error(f):
    try:
        f()
    except ValueError:
        return
    raise AssertionError('bad input accepted')


def exercise(out,tmp):
    def run(*cmd):
        return subprocess.check_output(cmd,cwd=tmp,text=True)
    flags=['-Wall','-Wextra','-Werror','-I',PKG]
    arch=['-target','arm64e-apple-macos','-ffreestanding','-Os']
    san=['-O2','-fsanitize=address,undefined','-fno-sanitize-recover=all']
    run('clang++','-std=c++17',*flags,*arch,'-fno-exceptions','-fno-rtti','-DTARGET_OBJECT',
        '-c',HERE/'host.cpp','-o','probe.o')
    run('clang','-std=c11',*flags,*arch,'-c',PKG/'GeniI2c.c','-o','geni-arm.o')
    run('clang','-std=c11',*flags,*arch,'-c',PKG/'QcomRpmh.c','-o','rpmh-arm.o')
    obj=(tmp/'probe.o').read_bytes()
    assert all(x in obj for x in (b'_x710_io_start',b'_x710_io_report',b'[x710 io2]',b'X710IOI',b'X710IOP',b'X710IOE',b'X710M165',b' gates1 ',b'X710M166',b' board2 ',b'X710M1616',b' pwr=%08x.%08x/%08x.%08x tries=%03x',b' init=%08x mid=%08x.%08x',b' touch=%02x',b' direct=2',b' evt=%08x.%08x',b'idtry=%u nack=%u',b'retries=%u',b' lines=%x%x%x%x check=%u fail=%x'))
    assert b'__mod_init_func' not in obj
    print('PASS arm64e Mach-O with mock XNU declarations, real GENI C object')
    print(run('llvm-size','probe.o','geni-arm.o','rpmh-arm.o').strip())
    boot=(PKG/'BootLog.c').read_text()
    put=extract(boot,'static size_t put(char *out','// The kernel')
    append=extract(boot,'    if (&x710_io_report)', '    // Append complete records after existing groups')
    (tmp/'record.c').write_text('#include <string.h>\n'+put+
        'extern unsigned x710_io_report(char *,unsigned) __attribute__((weak));\n'
        'size_t append_snapshot(char *boot_log_buffer,size_t LogBlock){\n'
        '  const unsigned LogSlotBlocks=1;\n  size_t text=0;\n'+append+'  return text;\n}\n')
    run('g++','-std=c++17',*flags,*san,'-no-pie',HERE/'power_test.cpp','-o','power_test')
    print(run('./power_test').strip())
    run('g++','-std=c++17',*flags,*san,'-no-pie',HERE/'test_c2.cpp','-o','test_c2')
    print(run('./test_c2').strip())
    run('gcc','-std=c11',*flags,*san,'-c',PKG/'GeniI2c.c','-o','geni.o')
    run('gcc','-std=c11',*flags,*san,'-c',PKG/'QcomRpmh.c','-o','rpmh.o')
    run('gcc','-std=gnu11',*flags,*san,'-c','record.c','-o','record.o')
    run('g++','-std=c++17',*flags,*san,'-no-pie',HERE/'host.cpp','geni.o','rpmh.o','record.o','-o','host')
    result=run('./host')
    for line in result.splitlines():
        if line.startswith('PASS'):print(line)
    samples=[r for r in result.splitlines() if r.startswith('[x710 io2]')]
    assert len(samples)==6 and " board2 " in samples[0] and " gates1 " in samples[1]
    (out/'board-simulated.txt').write_text(samples.pop(0)+'\n')
    (out/'simulated.txt').write_text('\n'.join(samples)+'\n')
    return samples[1:],samples[0]


def supply_tests(menu):
    chip=menu['entry'][0]
    assert chip['id']=='chip' and menu['boot']==dict(default='chip',timeout=3,rotate=10)
    def read(line):
        return analyze.analyze(capture(chip,line),menu)['input_trial']
    def base(code,path=0,err=0):
        return f'[x710 input2] {code} path={path} err={err} proto=0 hid=0 busy=0 cleanup=0'
    before='00030708.00030c80'
    after='80830708.80830ce4'
    mid='80830708.00030c80'
    unobserved='ffffff0d.ffffff0d'
    def record(line,tries='000',final=after,init='abcd0300',middle=mid):
        return f'{line} pwr={before}/{final} tries={tries} init={init} mid={middle}'
    idle=' lines=5aaa check=0 fail=0'
    clean=record(base(28,2)+idle,'700')
    r=read(clean)
    assert r['last']=='identified' and r['init_raw']==0xabcd0300 and r['init_diag_raw']==0xabcd
    assert r['init_error']==0 and r['init_mask']==3 and r['gpio_pairs']==['matched-pair']
    assert r['ldo_before']['l14b']['setpoint_raw']==3200
    assert r['ldo_mid']['l12b']['setpoint_raw']==1800 and r['ldo_mid']['l14b']['no_enable_bits']
    assert r['ldo_final']['l14b']['setpoint_raw']==3300 and 'ldo_after_50ms' not in r
    assert read(base(1))['last']=='waiting' and read(base(2))['last']=='no-display'
    for m in range(4):
        item=read(record(base(28,1),init=f'0000{m:02x}00'))
        assert item['init_mask']==m and item['last']=='identified' and not item['gpio_pairs']
    nack=record(base(32,2,4)+' idtry=1 nack=1 retries=2'+idle,'321')
    assert read(nack)['gpio_pairs']==['first-read-address','first-command','first-write-address']
    for reason in range(1,21):
        refused=record(base(38),init=f'ffff00{reason:02x}',middle=unobserved,final='ffffff07.ffffff08')
        r=read(refused)
        assert r['last']=='rail-inactive' and r['init_error']==reason and not r['gpio_pairs']
        assert r['ldo_mid']['l12b']['reason']=='not-sampled' and r['ldo_final']['l14b']['reason']=='bus-error'
    for invalid in ['00830708','80030708','80830707','ffffff07','ffffff0d']:
        require_error(lambda:read(record(base(28,1),middle=invalid+'.00030c80')))
        require_error(lambda:read(record(base(28,1),final=invalid+'.80830ce4')))
    for mv in (3296,3304):
        assert read(record(base(28,1),final='80830708.8083'+format(mv,'04x')))['init_error']==0
    for invalid in ['00830ce4','80030ce4','80830c80','80830ce9','ffffff0d']:
        require_error(lambda:read(record(base(28,1),final='80830708.'+invalid)))
    for bad in [clean.split(' init=')[0],clean.split(' mid=')[0],clean[:-1],clean+' init=00000000 mid='+mid,
                clean.replace('abcd0300','abcd0301'),clean.replace('abcd0300','abcd0400'),
                clean.replace('abcd0300','abcd00ff'),clean.replace('abcd0300','abcd000'),
                clean.replace('abcd0300','FFFF0300'),record(base(1)),record(base(2)),
                record(base(38)),record(base(38),init='00000315'),refused.replace('path=0','path=1'),
                refused.replace('busy=0','busy=1'),refused.replace('err=0','err=1'),
                refused.replace('cleanup=0','cleanup=1'),refused.replace('hid=0','hid=1'),
                refused.replace('tries=000','tries=100'),nack.replace('tries=321','tries=322')]:
        require_error(lambda:read(bad))
    print('PASS M16.12 supply telemetry, 20 refusal codes, 1800/3300 mV and PLDO rounding, ID and no-bus guards')
    return clean


def touch_tests(menu,clean):
    active,chip,current=menu['entry']
    assert [e['id'] for e in menu['entry']]==['control','chip','xnu']
    assert menu['boot']==dict(default='control',timeout=3,rotate=10)
    assert active['title']=='M16.15 TOUCH - calibrate two corners'
    assert chip['title']=='M16.15 CHECK - STM ID only, no clicks'
    def read(line,item=active):
        return analyze.analyze(capture(item,line),menu)['input_trial']
    def record(code,mask,hid=7):
        base=clean.replace('28 path',f'{code} path').replace('hid=0',f'hid={hid}')
        return f'{base} touch={mask:02x}'
    assert read(clean+' touch=00',chip)['last']=='identified'
    require_error(lambda:read(clean,chip))
    require_error(lambda:read(clean+' touch=01',chip))
    require_error(lambda:read(clean+' touch=00'))
    for item in (active,chip):
        for code in (1,2):
            line=f'[x710 input2] {code} path=0 err=0 proto=0 hid=0 busy=0 cleanup=0'
            assert 'touch_mask' not in read(line,item)
            require_error(lambda:read(line+' touch=00',item))
        off=('[x710 input2] 38 path=0 err=0 proto=0 hid=0 busy=0 cleanup=0 '
             'pwr=00030708.00030c80/ffffff07.ffffff08 tries=000 init=ffff0007 mid=ffffff0d.ffffff0d')
        assert read(off+' touch=00',item)['init_error']==7
        require_error(lambda:read(off,item))
        require_error(lambda:read(off+' touch=01',item))
    fields=('scan_succeeded','finger_seen','first_corner_accepted','calibration_complete',
            'press_submitted','release_submitted','drag_submitted')
    cases=((34,0),(14,1),(16,1),(37,3),(37,7),(22,7),(17,15),(17,31),(17,63),(17,95),(17,127))
    for code,mask in cases:
        result=read(record(code,mask,15 if mask&16 else 0 if code in (14,34) else 7))
        assert result['touch_mask']==mask and result['gpio_pairs']==['matched-pair']
        assert all(result[key]==bool(mask & 1<<i) for i,key in enumerate(fields))
        assert not result['desktop_response_verified'] and not result['keyboard_verified']
    assert read(record(16,15))['calibration_complete'] and read(record(37,15))['calibration_complete']
    fifo=record(17,15).replace('path=2','path=1').replace(' lines=5aaa check=0 fail=0','').replace('tries=700','tries=000')
    assert read(fifo)['path']=='geni-fifo'
    nack=record(32,0,0).replace('err=0','err=4').replace(' lines=',' retries=2 lines=').replace('tries=700','tries=321')
    assert read(nack)['gpio_pairs'][-1]=='first-write-address'
    assert read(nack.replace(' retries=',' idtry=1 nack=1 retries='),chip)['nack_at']=='address-write'
    fail=record(35,3).replace('err=0','err=2')
    for mask in range(1,256):
        parsed=read(fail+f' cal={mask:02x} evt=6122807b.20e000df')
        assert parsed['calibration_mask']==mask and len(parsed['calibration_flags'])==mask.bit_count()
        assert parsed['last_fifo_fault']['completed_bytes']==223
    for suffix in ('00','0','000','FF','01 cal=02'):
        require_error(lambda:read(fail+' cal='+suffix))
    require_error(lambda:read(clean+' touch=00 cal=01',chip))
    require_error(lambda:read(record(34,0,0)+' cal=01'))
    print('PASS 255 calibration masks, invalid masks, CHECK isolation and simultaneous FIFO failure')
    first=read(fail+' evt=60210001.00100001')['last_fifo_fault']
    assert first['delay']=='SCL' and first['command']=='0x60' and not first['stop_ok']
    more=read(record(37,3)+' evt=61228048.10200001')['last_fifo_fault']
    assert more['delay']=='byte' and more['command']=='0x61' and more['stop_ok']
    assert more['completed_bytes']==1 and more['requested_bytes']==32 and more['clears']==1
    for suffix in ('60210001.00200001','61210001.00100011','61210001.30100001','62210001.00100001'):
        require_error(lambda:read(fail+' evt='+suffix))
    require_error(lambda:read(clean+' touch=00 evt=60210001.00100001',chip))
    print('PASS FIFO timeout reason, first/remaining selector, byte progress, clear count and invalid telemetry')
    good=record(17,15)
    require_error(lambda:read(good+' direct=2'))
    for bad in [good[:-1],good+'0',good+' touch=0f',good[:-1]+'F',good.split(' touch=')[0],
                good.replace('tries=700','tries=000'),good.replace('tries=700','tries=100'),
                good.replace('init=abcd0300','init=abcd0301'),good.replace('80830708','00030708'),
                good.replace(' touch=0f','').replace(' init=', ' touch=0f init='),
                record(16,0),record(37,1),record(17,7),record(17,255)]:
        require_error(lambda:read(bad))
    route=dict(path='gpio-i2c',gpio_pairs=['matched-pair'])
    for mask in range(256):
        if mask not in (0,1,3,7,15,31,63,95,127):
            require_error(lambda:analyze.touch_report(mask,22,'control',route,0))
    require_error(lambda:analyze.touch_report(31,17,'control',route,63))
    print('PASS M16.15 pointer and ID menus, cumulative touch flags, scan and both calibration corners, strict refusals')



def direct_tests(menu,clean):
    active,chip,current=menu['entry']
    assert [e['id'] for e in menu['entry']]==['control','chip','xnu']
    assert menu['boot']==dict(default='control',timeout=3,rotate=10)
    assert active['title']=='M16.16 TOUCH - direct single finger'
    assert chip['title']=='M16.16 CHECK - STM ID only, no clicks'
    def read(line,item=active):
        return analyze.analyze(capture(item,line),menu)['input_trial']
    def record(code,mask,hid=7):
        base=clean.replace('28 path',f'{code} path').replace('hid=0',f'hid={hid}')
        return f'{base} touch={mask:02x}'
    direct=' direct=2'
    assert read(clean+' touch=00',chip)['last']=='identified'
    for suffix in ('',' touch=01',' touch=00 direct=2',' touch=01 direct=2'):
        require_error(lambda:read(clean+suffix,chip))
    for code in (1,2):
        line=f'[x710 input2] {code} path=0 err=0 proto=0 hid=0 busy=0 cleanup=0'
        assert 'touch_mask' not in read(line)
        require_error(lambda:read(line+direct))
    for mask in (1,3):
        nohid=record(14,mask,1)
        assert read(nohid)['direct_rotation'] is None
        require_error(lambda:read(nohid+direct))
    assert not read(record(34,0))['scan_succeeded']
    assert read(record(35,1))['direct_rotation'] is None
    for mask in (1,3,0x13,0x33,0x53,0x73):
        line=record(17,mask,15 if mask&16 else 7)
        report=read(line+direct)
        assert report['last']=='active' and report['direct_rotation']==2
        assert report['touch_mask']==mask and report['scan_succeeded']
        assert not report['first_corner_accepted'] and not report['calibration_complete']
        assert not report['desktop_response_verified'] and not report['keyboard_verified']
        for bit,key in ((2,'finger_seen'),(16,'press_submitted'),(32,'release_submitted'),(64,'drag_submitted')):
            assert report[key]==bool(mask&bit)
        require_error(lambda:read(line))
    line=record(17,1)+direct
    fifo=line.replace('path=2','path=1').replace(' lines=5aaa check=0 fail=0','').replace('tries=700','tries=000')
    assert read(fifo)['path']=='geni-fifo'
    failed=record(35,3).replace('err=0','err=2')
    evt=' evt=6122807b.20e000df'
    assert read(failed+direct+evt)['last_fifo_fault']['completed_bytes']==223
    for bad in [line[:-1],line[:-1]+'1',line+direct,line+' cal=01',line.replace(direct,' cal=01'),
                line.replace('hid=7','hid=1'),line.replace('tries=700','tries=100'),
                record(16,1)+direct,record(37,3)+direct,record(14,3)+direct,
                record(35,0)+direct,record(35,3),record(17,15)+direct,failed+evt+direct]:
        require_error(lambda:read(bad))
    route=dict(path='gpio-i2c',gpio_pairs=['matched-pair'],pointer_started=True)
    for mask in range(256):
        if mask not in (0,1,3,0x13,0x33,0x53,0x73):
            require_error(lambda:analyze.touch_report(mask,17,'control',route,0,True,True))
    require_error(lambda:analyze.touch_report(0x13,17,'control',route,0x33,True,True))
    print('PASS M16.16 direct rotation, no calibration, HID and scan guards, FIFO failures and ID-only isolation')


def menus(old,rows,observed,out):
    def menu(ti=None):
        return build.menu_from(old,bands=True,io_probe=True,touch_id=ti)
    for invalid in (-1,0,65535,65536):
        require_error(lambda:menu(invalid))
    require_error(lambda:build.menu_from(old,io_probe=True))
    require_error(lambda:build.menu_from(old,bands=True,touch_id=4))
    baseline=tomllib.loads(build.menu_from(old,bands=True).decode())
    default=tomllib.loads(menu().decode())
    assert default['boot']==baseline['boot'] and default['entry'][1]==baseline['entry'][1]
    combined=default['entry'][0]
    assert {'xb=1','xi=1','build-tag=X710M164','dpu-scanout=0'}<=set(combined['args'].split())
    data=analyze.analyze(capture(combined,rows[0]+'\n[display xs1] 10 4 3 1 0\n'),default)
    assert data['io']['last']['bluetooth']['sampled'] and data['display_sync']['resumed']==3
    assert not data['io']['last']['bluetooth']['hci_verified'] and not data['bands']['has_samples']
    verify.service_test(build.display_service(bands=True,io_probe=True),
                        [combined['args'],default['entry'][1]['args'],'build-tag=X710r10'],True)
    assert default['entry'][-2:]==baseline['entry'][-2:]
    assert [e['id'] for e in default['entry'][2:-2]]==['observe','identify']
    (out/'menu.toml').write_bytes(menu())
    require_error(lambda:build.menu_from(old,bands=True,paired=True))
    paired=build.menu_from(old,bands=True,io_probe=True,paired=True)
    (out/'paired.toml').write_bytes(paired)
    profile=tomllib.loads(paired.decode())
    primary,control=profile['entry'][:2]
    assert primary['args']==combined['args'].replace('X710M164','X710M165') and len(primary['args'])==995
    assert control['args']==combined['args'] and profile['entry'][2:]==default['entry'][2:]
    assert profile['boot']==default['boot'] and primary['id']=='xnu' and control['id']=='control'
    verify.service_test(build.display_service(bands=True,io_probe=True,paired=True),
                        [primary['args'],control['args'],default['entry'][1]['args']],True)
    def replay(line):
        return analyze.analyze(capture(primary,rows[0]+'\n'+line+'\n'),profile)
    trial=replay('[display xs2] 10 4 3 1 0 12 1')
    assert trial['io']==data['io'] and not trial['bands']['has_samples']
    assert trial['display_sync']==dict(data['display_sync'],paired_frames=12,fallback_frames=1)
    assert replay('')['display_sync'] is None
    gates=analyze.analyze(capture(primary,observed+'\n'),profile)['io']['last']['gates']
    assert gates['stage']=='transfer-threshold' and gates['early']['touch_votes']==13
    assert gates['late']['touch_votes']==15 and gates['late']['wifi_votes']==41
    assert gates['early']['touch_clock_off']==18 and gates['late']['touch_clock_off']==16
    assert gates['late']['wifi_domains']==2 and gates['late']['mux_44_45']==[1,1]
    require_error(lambda:analyze.io_report([observed],build.COMBINED,control['args']))
    require_error(lambda:analyze.io_report([observed+' 0'],build.PAIRED,primary['args']))
    require_error(lambda:analyze.io_report([observed.replace('gates1 2','gates1 1')],build.PAIRED,primary['args']))
    require_error(lambda:analyze.io_report([observed.replace('gates1 2 1 13','gates1 2 1 32')],build.PAIRED,primary['args']))
    assert analyze.gate_report('3'+' 0'*16)==dict(stage='timeout',early=None,late=None)
    print('PASS two read-only gate samples, transfer threshold, timeout, invalid read and tag guard')
    for bad in ('[display xs1] 10 4 3 1 0','[display xs2] 10 4 3 1 0 12',
                '[display xs2] 10 4 3 1 0 12 4294967296','[display xs2] 10 4 3 1 0 -1 0'):
        require_error(lambda:replay(bad))
    assert analyze.analyze(capture(control,rows[0]+'\n[display xs1] 10 4 3 1 0\n'),profile)['menu_id']=='control'
    print('PASS M16.5 paired profile, M16.4 control and I/O compatibility')
    require_error(lambda:build.menu_from(old,bands=True,io_probe=True,board=True))
    selected=build.menu_from(old,bands=True,io_probe=True,paired=True,board=True)
    (out/'board.toml').write_bytes(selected)
    layout=tomllib.loads(selected.decode())
    current,baseline5=layout['entry'][:2]
    assert current['args']==primary['args'].replace('X710M165','X710M166')
    assert baseline5['args']==primary['args'] and layout['entry'][2:]==profile['entry'][-2:]
    assert [e['id'] for e in layout['entry']]==['xnu','control','reset','shutdown']
    opts=dict(bands=True,io_probe=True,paired=True,board=True)
    for tid in (0,1,0x1234,65534):
        require_error(lambda:build.menu_from(old,touch_id=tid,**opts))
        require_error(lambda:build.build(None,None,None,touch_id=tid,**opts))
    for e in (current,baseline5):
        assert {'xi=1','xb=1','dpu-scanout=0','fb-half=2'} <= set(e['args'].split())
        assert not any(t.startswith('ti=') for t in e['args'].split())
    assert all(tag.encode() not in build.display_service(**opts) for tag in build.IO_TAGS)
    assert hashlib.sha256(paired).hexdigest()=='bfa9f8a65a9993322354f771f058e3288f9ca8caacbec2a288b15a4f8dfd82b7'
    print('PASS restricted board menu, active modes rejected, unchanged M16.5 menu')
    verify.service_test(build.display_service(bands=True,io_probe=True,paired=True,board=True),
                        [current['args'],baseline5['args'],control['args']],True)
    row=(out/'board-simulated.txt').read_text()
    def parse_board(line):
        return analyze.analyze(capture(current,line),layout)['io']['last']['board']
    record=parse_board(row)
    assert record['database']=='parsed' and len(record['resources'])==10 and record['hw_gating']==['S_AHB']
    assert record['touch_blockers']==['missing-vote','clock-off','pin-mux','line-low']
    assert record['wifi_blockers']==['missing-vote','clock-off','domain-off','enable-or-reset']
    require_error(lambda:parse_board(row.split(' board2')[0]))
    require_error(lambda:parse_board(row.replace('board2 5 1023','board2 5 1024')))
    require_error(lambda:parse_board(row.replace('284 204','284 0')))
    require_error(lambda:parse_board(row.strip().rsplit(' ',1)[0]))
    old_row=row.strip().rsplit(' ',2)[0].replace(' board2 ',' board1 ')
    assert parse_board(old_row)['wifi_gpio_disagreement'] is None
    assert record['wifi_gpio_compared']==[] and record['wifi_gpio_disagreement'] is None
    def readback(outputs,levels,known,latch):
        return analyze.board_report(f'5 1023 1 {outputs} {levels} 0 1 1 {known} {latch}',None,2)
    for latch in (0,8,64,72):
        for raw in (0,8,64,72):
            d=readback(72,raw,72,latch)
            assert d['wifi_gpio_disagreement']==[gpio for bit,gpio in ((8,80),(64,94)) if (raw^latch)&bit]
            assert d['wifi_gpio_compared']==[80,94] and not d['rails_enabled_verified']
    assert readback(8,64,8,8)['wifi_gpio_disagreement']==[80]
    assert readback(72,0,0,0)['wifi_gpio_disagreement'] is None
    require_error(lambda:readback(8,0,72,0))
    require_error(lambda:readback(72,0,8,64))
    require_error(lambda:readback(1,1,1,1))
    def evidence(*lines):
        return analyze.io_report(lines,build.BOARD,current['args'])
    before=row.split(' gates1 ')[0]
    early=row.split(' gates1 ')[1].split(' board2 ')[0].split()[1:9]
    first=before+' gates1 1 '+' '.join(early)+' 0'*8
    for phase,report in [('missing',evidence()),('no-gates',evidence(before)),('initial',evidence(first))]:
        assert report['board_stage']==phase and not report['board_sample_valid'] and not report['board_sample_complete']
    assert evidence(before,first,row,row)['board_sample_valid']
    assert evidence(row.replace('gates1 2 ','gates1 3 '))['board_stage']=='timeout'
    invalid=evidence(row.split(' board2 ')[0]+' board2 1 0 0 0 0 0 1 1 0 0')
    assert invalid['board_sample_complete'] and not invalid['board_sample_valid']
    for end in (first,before,old_row):
        require_error(lambda:evidence(row,end))
    print('PASS board2 raw/latch matrix, invalid fields, legacy board1, missing/invalid/late records')
    require_error(lambda:analyze.analyze(capture(primary,row),profile))
    assert analyze.board_report('2 0 0 0 0 0 1 1',None)['resources'] is None
    blocked=row.replace('board2 5 1023','board2 5 895')
    assert 'smpg5' not in parse_board(blocked)['resources']
    print('PASS M16.6 SHLOG inventory and independent validation of blocker masks')
    # The original M16.6 menu remains the same. Input is a separate
    # second boot item, not an alias for any observer or standalone I/O mode.
    assert hashlib.sha256(selected).hexdigest()=='bb61700aa81157f80782de2fe6dd06aff27eba963929b4342df6814cfd701701'
    require_error(lambda:build.menu_from(old,bands=True,io_probe=True,paired=True,input_trial=True))
    require_error(lambda:build.menu_from(old,touch_id=0x3936,input_trial=True,**opts))
    inp=build.menu_from(old,input_trial=True,**opts)
    (out/'input.toml').write_bytes(inp)
    trial=tomllib.loads(inp.decode())
    assert trial['entry'][0]==current and trial['entry'][3:]==layout['entry'][2:]
    active=trial['entry'][1]
    assert active['args']==current['args'].replace('X710M166','X710M1616').replace('xi=1','xi=5')
    chip=trial['entry'][2]
    assert chip['id']=='chip' and chip['args']==active['args'].replace('xi=5','xi=6')
    assert len(active['args'].encode())==len(chip['args'].encode())==996 and trial['boot']['default']=='xnu'
    service=build.display_service(input_trial=True,**opts)
    verify.service_test(service,[current['args'],active['args'],baseline5['args']],True)
    # Exercise the previous retry format on its own menu, including its strict suffix rules.
    def as9(e):
        return dict(e,args=e['args'].replace('X710M1616','X710M169'))
    v9=dict(trial,entry=[current,as9(active),as9(chip),*trial['entry'][3:]])
    def current_report(line,item=active):
        return analyze.analyze(capture(as9(item),line),v9)['input_trial']
    wire='[x710 input2] 17 path=2 err=0 proto=0 hid=31 busy=0 cleanup=0'
    assert current_report(wire)['shortcut_submitted'] and current_report(wire)['path']=='gpio-i2c'
    assert current_report(wire.replace('17 path','28 path').replace('hid=31','hid=0'),chip)['last']=='identified'
    for bad in (wire.replace('err=0','err=9'),wire.replace('17 path','28 path'),wire.replace('path=2','path=5'),
                wire.replace('hid=31','hid=64'),wire.replace('proto=0','proto=2'),'[x710 input1] 17'):
        require_error(lambda:current_report(bad))
    require_error(lambda:current_report(wire,chip))
    for code,name in [(29,'wire-engine-busy'),(31,'wire-lines-low'),(32,'wire-id-failure'),(35,'wire-read-failure'),(37,'event-received')]:
        assert current_report(wire.replace('17 path',str(code)+' path').replace('hid=31','hid=0'))['last']==name
    nack='[x710 input2] 32 path=2 err=4 proto=0 hid=0 busy=0 cleanup=0'
    old_chip=dict(chip,args=chip['args'].replace('X710M1616','X710M168'))
    v8=dict(trial,entry=[current,old_chip,*trial['entry'][3:]])
    def v8_report(line):
        return analyze.analyze(capture(old_chip,line),v8)['input_trial']
    assert v8_report(nack)['wire_error']=='nack' and 'id_attempt' not in v8_report(nack)
    for attempt in (1,2):
        for pos,location in enumerate(('address-write','id-command','address-read'),1):
            line=f'{nack} idtry={attempt} nack={pos}'
            require_error(lambda:current_report(line,chip))
            require_error(lambda:current_report(line+' retries=1',chip))
            line+=' retries=2'
            parsed=current_report(line,chip)
            assert parsed['id_attempt']==attempt and parsed['nack_at']==location
            require_error(lambda:v8_report(line))
            require_error(lambda:current_report(line,active))
    for bad in (' idtry=0 nack=1',' idtry=2',' nack=2',' idtry=1 nack=4',' idtry=1 nack=1'*2):
        require_error(lambda:current_report(nack+bad+' retries=2',chip))
    for before,after in (('32 path','28 path'),('path=2','path=1'),('err=4','err=0'),('busy=0','busy=1')):
        require_error(lambda:current_report(line.replace(before,after),chip))
    success=wire.replace('17 path','28 path').replace('hid=31','hid=0')
    for count in (1,2):
        tail=f' retries={count}'
        for value,item in [(wire,active),(nack,active),(nack.replace('err=4','err=2'),chip),(success,chip)]:
            assert current_report(value+tail,item)['id_retries']==count
        require_error(lambda:v8_report(success+tail))
    for value in (nack,line+' retries=0',line+' retries=3',line+' retries=1 retries=2',
                  success.replace('28 path','1 path')+tail,success.replace('path=2','path=1')+tail,
                  success.replace('path=2','path=0'),success.replace('err=0','err=4'),
                  success.replace('cleanup=0','cleanup=1'),nack+tail+' idtry=2 nack=3'):
        require_error(lambda:current_report(value,chip))
    print('PASS bounded GPIO retry counts on both entries and strict ID-only evidence')
    print('PASS all six GPIO ID NACK locations, invalid suffixes, old logs and menu gates')
    # Keep decoding the unmodified M16.10 records with their own arguments.
    def as10(e):return dict(e,args=e['args'].replace('X710M1616','X710M1610'))
    v10=dict(trial,entry=[current,as10(active),as10(chip),*trial['entry'][3:]])
    def sample_report(line,item=chip):
        return analyze.analyze(capture(as10(item),line),v10)['input_trial']
    def sample_line(stage,err,detail,cleanup=0):
        return (f'[x710 input2] {stage} path=2 err={err} proto=0 hid=0 busy=0 cleanup={cleanup} '
                f'lines={detail}')
    fixtures = [
        (28,0,'aaaa check=0 fail=0',0,'none'),
        (28,0,'a9aa check=0 fail=0',0,'none'),
        (31,1,'aa66 check=2 fail=6',0,'settle'),
        (36,5,'aabb check=4 fail=b',1,'ownership'),
        (31,1,'aaa9 check=3 fail=9',0,'retry'),
        (31,1,'ae00 check=1 fail=e',1,'configured-invalid'),
        (31,1,'aaaa check=2 fail=9',0,'settle'),
        (32,1,'aaaa check=5 fail=6',0,'id-transfer'),
        (30,0,'f000 check=0 fail=0',0,'none'),
        (29,0,'0000 check=0 fail=0',0,'none'),
        (36,5,'aaaa check=4 fail=a',0,'ownership')]
    for stage,err,data,cleanup,point in fixtures:
        row=sample_line(stage,err,data,cleanup)
        result=sample_report(row)
        assert result['line_check']==point and result['cleanup_failed']==bool(cleanup)
        require_error(lambda:current_report(row,chip))
    for digit,sda,scl in [('5','low','low'),('6','high','low'),('9','low','high'),
                          ('b','invalid','high'),('e','high','invalid'),('f','invalid','invalid')]:
        result=sample_report(sample_line(31,1,f'aaaa check=2 fail={digit}'))
        assert result['line_samples']['failed_sample']==dict(sda44=sda,scl45=scl)
        assert result['line_samples']['last_guard']==dict(sda44='high',scl45='high')
    ok=' lines=5aaa check=0 fail=0'
    for count in (1,2):
        assert sample_report(success+f' retries={count}'+ok)['id_retries']==count
    assert sample_report(success.replace('path=2','path=1'))['last']=='identified'
    assert sample_report(wire+ok,active)['shortcut_submitted']
    for attempt in (1,2):
        for pos in (1,2,3):
            result=sample_report(nack+f' idtry={attempt} nack={pos} retries=2'+ok)
            assert result['id_attempt']==attempt and result['wire_error']=='nack'
    for bad in (success,success+ok+ok,success+ok[:-1],success+ok.upper(),success+ok+' retries=1',
                success.replace('path=2','path=1')+ok,success.replace('28 path','1 path')+ok,
                success+ok.replace('5aaa','a9a9'),success+ok.replace('5aaa','baaa'),success+ok.replace('5aaa','1aaa'),
                success+ok.replace('fail=0','fail=9'),sample_line(31,1,'aaaa check=2 fail=a'),
                sample_line(31,1,'aa99 check=2 fail=6'),sample_line(31,1,'aaaa check=5 fail=9'),
                sample_line(32,1,'aaaa check=0 fail=0'),sample_line(28,0,'aa66 check=2 fail=6'),
                sample_line(31,1,'aa00 check=1 fail=9'),sample_line(31,1,'aaaa check=2 fail=0'),
                sample_line(31,1,'aaaa check=3 fail=6').replace(' lines=', ' retries=2 lines=')):
        require_error(lambda:sample_report(bad))
    print('PASS M16.10 per-line evidence, passive recovery, six guard codes and strict refusals')
    prior=dict(active,args=active['args'].replace('X710M1616','X710M167').replace('xi=5','xi=4'))
    legacy=dict(trial,entry=[current,prior,*trial['entry'][3:]])
    def trial_report(line):
        return analyze.analyze(capture(prior,line),legacy)['input_trial']
    assert trial_report('')['last']=='missing'
    assert trial_report('[x710 input1] 10')['last']=='lines-low'
    assert trial_report('[x710 input1] 16')['last']=='calibrate'
    assert trial_report('[x710 input1] 17')==dict(last='active',stages=['active'],
                                                    desktop_response_verified=False,keyboard_verified=False)
    assert trial_report('[x710 input1] 7')['last']=='no-protocol'
    for i,why in [(23,'revision-unreadable'),(25,'interface-unreadable'),(26,'fifo-disabled'),(27,'prepare-rejected')]:
        assert trial_report(f'[x710 input1] {i}')['last']==why
    for proto in (0,1,2,4,255):
        detail=trial_report(f'[x710 input1] 24 proto={proto}')
        assert detail['observed_protocol']==proto and detail['last']=='protocol-mismatch'
    for bad in ('28','24','24 proto=3','24 proto=256','24 proto=00','24 proto=-1','26 proto=1','7 proto=0'):
        require_error(lambda:trial_report('[x710 input1] '+bad))
    print('PASS legacy stage 7 preserved, new GENI rejection codes and invalid protocol records')
    require_error(lambda:trial_report('[x710 input1] 17 2'))
    require_error(lambda:trial_report(row))
    print('PASS M16.10 identifier and input entries, guarded status reporting, unchanged M16.6 default and no keystroke data')
    slim=build.id_first_menu(inp)
    (out/'id-first.toml').write_bytes(slim)
    m=tomllib.loads(slim.decode())
    assert m['entry']==[chip,current] and m['boot']==dict(default='chip',timeout=3,rotate=10)
    published=build.touch_first_menu(inp)
    (out/'touch-first.toml').write_bytes(published)
    assert build.sha(published)=='0f8afb8e400123998d7fd1e090909bd95c07cae7cd2b7478118a88147ebb41ed'
    prior15=(published.replace(b'X710M1616',b'X710M1615').replace(b'M16.16',b'M16.15')
                     .replace(b'direct single finger',b'calibrate two corners'))
    assert build.sha(prior15)=='6a491422aa8773c6fe66780bb49f2d081b2a03a291106c3d5281608bae75ae17'
    prior13=prior15.replace(b'X710M1615',b'X710M1613').replace(b'M16.15',b'M16.13')
    assert build.sha(prior13)=='fe59fa39df9a7234b19ac8ea016a355016a2ed8552903567f89239b8eab80e59'
    prior14=prior15.replace(b'X710M1615',b'X710M1614').replace(b'M16.15',b'M16.14')
    assert build.sha(prior14)=='71ef3c69e4bd0f1a7875736dc5b29b52afc6ee9da5728420f3a6951bb80763e3'
    automatic=tomllib.loads(published.decode())
    assert automatic['entry']==[active,chip,current]
    require_error(lambda:build.touch_first_menu(inp.replace(b'xi=5',b'xi=6')))
    require_error(lambda:build.build(None,None,None,touch_first=True,**opts))
    require_error(lambda:build.build(None,None,None,touch_first=True,id_first=True,input_trial=True,**opts))
    # Retain the original M16.12 two-entry release for the supply-only format.
    slim12=slim.replace(b'M16.16',b'M16.12').replace(b'X710M1616',b'X710M1612')
    assert build.sha(slim12)=='ea156fc4fdbe1a216ed30c60ab5f6d86d352a889d6527bcc09f91eb5a959dae7'
    m12=tomllib.loads(slim12.decode())
    fresh=supply_tests(m12)
    require_error(lambda:analyze.analyze(capture(m12['entry'][0],fresh+' touch=00'),m12))
    touch_tests(tomllib.loads(prior15.decode()),fresh)
    direct_tests(automatic,fresh)
    # Replay M16.11 using that release's chip arguments, with no M16.12 extension.
    previous=tomllib.loads(slim12.replace(b'M16.12',b'M16.11').replace(b'X710M1612',b'X710M1611').decode())
    def check11(text):return analyze.analyze(capture(previous['entry'][0],text),previous)['input_trial']
    require_error(lambda:check11(fresh))
    extra=' pwr=80800708.80800ce4/80800708.80800ce4 tries='
    clean=success+ok+extra+'700'
    require_error(lambda:analyze.analyze(capture(chip,clean),m))
    r=check11(clean)
    assert r['last']=='identified' and r['gpio_pairs']==['matched-pair']
    assert r['ldo_before']['l12b']['setpoint_raw']==1800 and r['ldo_after_50ms']['l14b']['setpoint_raw']==3300
    r=check11(clean.replace('80800708','ffffff07'))
    assert r['ldo_before']['l12b']==dict(valid=False,reason='timeout')
    failed=nack+' idtry=1 nack=1 retries=2'+ok+extra+'321'
    assert check11(failed)['gpio_pairs']==['first-read-address','first-command','first-write-address']
    off='[x710 input2] 38 path=0 err=0 proto=0 hid=0 busy=0 cleanup=0'+extra.replace('80800ce4','00000c80')+'000'
    assert check11(off)['last']=='rail-inactive'
    for value in [clean[:-1],clean[:-3]+'000',clean.replace('80800708','ffffff00'),success+ok,
                  failed[:-1]+'2',failed[:-3]+'701',clean.replace('80800ce4','00000c80'),
                  off.replace('00000c80','80800ce4'),off[:-3]+'100']:
        require_error(lambda:check11(value))
    require_error(lambda:sample_report(clean))
    print('PASS M16.11 two-entry default ID, PMIC raw readings and errors, per-pair history, mismatched data')
    upper=tomllib.loads(menu(65534).decode())
    assert max(len(e.get('args','')) for e in upper['entry'])<1000
    full=tomllib.loads(menu(0x1234).decode())
    entries=full['entry'][2:-2]
    assert [e['id'] for e in entries]==['observe','identify','events']
    args=[e['args'] for e in entries]
    for i,line in enumerate(args,1):
        assert f'xi={i}' in line.split() and line.endswith('log-reserve=1024')
        assert not any(t.partition('=')[0] in ('wifi','touch','bluetooth','data-reset','xb') for t in line.split())
    job=build.display_service(bands=True,io_probe=True)
    verify.service_test(job,[args[0],args[1],'build-tag=X710M161'],True)
    verify.service_test(job,[args[2],baseline['entry'][0]['args'],'build-tag=X710r10'],True)
    parsed=[]
    for entry,text in zip([entries[0],*entries],rows):
        value=analyze.analyze(capture(entry,text+'\n'),full)['io']
        assert value['snapshots']==2 and not value['wifi_online_verified'] and not value['touch_hid_verified']
        parsed.append(value)
    assert parsed[0]['last']['pci_id']=='17cb:1103' and parsed[0]['last']['touch_status']=='ready-for-id'
    assert parsed[1]['last']['wifi_status']=='domain-off' and parsed[1]['last']['pci_id'] is None
    assert parsed[2]['last']['pci_id']=='17cb:1107' and parsed[2]['last']['wifi_status']=='unexpected-endpoint'
    assert parsed[3]['last']['presses']==2 and parsed[3]['last']['releases']==2 and parsed[3]['last']['peak_contacts']==2
    require_error(lambda:analyze.io_report([rows[-1]],'X710IOE',args[2].replace('ti=4660','ti=4661')))
    require_error(lambda:analyze.io_report([rows[0]],'X710IOI',args[1]))
    require_error(lambda:analyze.io_report([rows[0]+'\n'+rows[0]],'X710IOP',args[0]))
    require_error(lambda:analyze.io_report([rows[0][:-3]],'X710IOP',args[0]))
    require_error(lambda:analyze.io_report([rows[0].replace('285415371','0')],'X710IOP',args[0]))
    assert analyze.io_report([],'X710IOP',args[0])['last'] is None
    (out/'simulated.json').write_text(json.dumps(dict(simulated=True,runs=parsed),indent=2)+'\n')
    print('PASS SHLOG001 v5 end-to-end, missing, mixed, malformed and wrong-ID reports')
    print('PASS M16.4 synchronized desktop and combo radio checks. Diagnostic argument lengths', [len(e.get('args','')) for e in upper['entry'][:-2]])


def run_all(old_menu,out):
    out.mkdir(exist_ok=True,parents=True)
    with tempfile.TemporaryDirectory() as temp:
        rows,observed=exercise(out,Path(temp))
        menus(old_menu.read_bytes(),rows,observed,out)
    for name in ['scripts/build-gop-legacy-display-27.py','scripts/m16/build.py','scripts/m16/verify.py']:
        compile((ROOT/name).read_bytes(),name,'exec')
    print('Menu SHA-256',hashlib.sha256((out/'menu.toml').read_bytes()).hexdigest())


if __name__=='__main__':
    if not __debug__:
        raise RuntimeError('assertions required')
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('old_menu',type=Path)
    parser.add_argument('out',type=Path)
    opt=parser.parse_args()
    run_all(opt.old_menu,opt.out)
