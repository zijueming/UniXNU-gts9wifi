"""Build the pinned display stage, run real conversion/report code and parse synthetic SHLOG."""
import argparse
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import tomllib

import analyze
import build
import cadence
import verify

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'scripts'))
from sheng_dpu9_frontend import stage_frontend


def extract(source,start,stop):
    start = source.index(start)
    return source[start:source.index(stop,start)]


def harness(gop, tmp):
    stage_frontend(gop,ROOT/'package/display',tmp)
    s = (tmp/'NativeLegacyDisplay.cpp').read_text()
    assert 'if(!xb && nativeFull && !bypassThisFrame && native_legacy_gpu_offer' in s
    assert 'if(!ordinal && primary)x710::cancel();' in s
    assert 'x710::cancel();\n            // Validated blank swap' in s
    convert = extract(s,'static uint8_t *halfTable()', '#if defined(NATIVE_LEGACY_MACOS)')
    branch = extract(s,'            auto dst=reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress());',
                     '            return;\n        }\n        if(!native_legacy_copy_layout')
    (tmp/'conversion.inc').write_text(convert)
    (tmp/'transfer.inc').write_text(branch)
    c = (ROOT/'package/BootLog.c').read_text()
    put = extract(c,'static size_t put(char *out','// The kernel')
    dump = extract(c,'    if (log_display_on && &x710_band_report)', '    LOG_AT("ufs slot write")')
    (tmp/'log.c').write_text('#include <string.h>\n'+put+
        'extern unsigned x710_band_report(unsigned *,char *,unsigned) __attribute__((weak));\n'
        'size_t snapshot(char *boot_log_buffer,size_t LogBlock) {\n'
        '  const unsigned log_display_on=1,LogSlotBlocks=1;\n  size_t text=0;\n'+dump+'  return text;\n}\n')
    source = ROOT/'scripts/m16/bands_test.cpp'
    flags = ['-std=c++17','-Wall','-Wextra','-Werror','-I',str(gop),'-I',str(tmp)]
    def run(*args):
        subprocess.run(args,cwd=tmp,check=True)
    run('clang++',*flags,'-target','arm64e-apple-macos','-ffreestanding','-fno-exceptions',
        '-fno-rtti','-Os','-DTARGET_OBJECT','-c',source,'-o','probe.o')
    obj = (tmp/'probe.o').read_bytes()
    assert all(s in obj for s in (b'[display xb1]',b'X710M163A',b'X710M163B',b'X710M165',b'X710M166',b'[display xs2]',b'_x710_band_report'))
    print('PASS pinned stage and freestanding arm64e Mach-O fragment',len(obj),'bytes')
    # Keep the actual embedded instructions for the arm64e compile above.
    # Only the Linux test replaces counters and the barrier with a fault injection point.
    linux = []
    for line in branch.splitlines():
        if '__asm__' in line:
            if 'dsb sy' in line:
                line = ('if(corrupt) { for(unsigned y=192;y<448;++y) for(unsigned x=0;x<2560;++x)'
                        ' static_cast<volatile uint32_t *>(dst)[y*(video.v_rowBytes/4)+x]=0xff000000; }')
            else:
                line = line.split(';')[0]+'=tick;'
        linux.append(line)
    (tmp/'transfer.inc').write_text('\n'.join(linux)+'\n')
    opts = ['-O2','-fsanitize=address,undefined','-fno-sanitize-recover=all']
    run('gcc',*opts,'-Wall','-Wextra','-Werror','-c','log.c')
    run('g++',*flags,*opts,'-no-pie',source,'log.o','-o','test')


def capture(entry, text):
    tag = next(a.split('=')[1] for a in entry['args'].split() if a.startswith('build-tag='))
    buf = bytearray(32*1024*1024)
    struct.pack_into('<8sIIQQ14I',buf,0,b'SHLOG001',5,168,1,31026944,8192,1,32,0,33,16,509,2,4,2,0,0,0,2)
    buf[88:88+len(tag)] = tag.encode()
    for i in range(2):
        offset = (33+16*i)*4096
        row = (f'#slot {i} t={2*i}s tag={tag}\n[cmdline] len={len(entry["args"])} '
               f'autoreset=0 tail={entry["args"][-80:]}\n'+text).encode()
        assert len(row)<65536
        buf[offset:offset+len(row)] = row
    return buf


def run_suite(gop, old, output):
    output.mkdir(parents=True,exist_ok=True)
    with TemporaryDirectory() as scratch:
        tmp = Path(scratch)
        harness(gop,tmp)
        a,b = build.BAND_TAGS
        menu = build.menu_from(old,bands=True)
        entries = tomllib.loads(menu.decode())['entry'][:2]
        assert all(len(e['args'])==991 for e in entries)
        for i,e in enumerate(entries):
            assert {'dpu-scanout=0','fb-half=2','vsync=120','log-display=1',f'xb={i+1}'} <= set(e['args'].split())
        args = [e['args'] for e in entries]
        verify.service_test(build.display_service(bands=True),args+['build-tag=X710M161'],True)
        (output/'menu.toml').write_bytes(menu)
        def run(m,tag,half,dpu,expect,cancel=False,xi=1):
            env = dict(os.environ)
            if cancel:
                env['TEST_CANCEL']='1'
            return subprocess.check_output([tmp/'test',str(m),tag,str(half),str(dpu),str(expect),str(xi)],
                                           env=env,cwd=tmp,text=True)
        for opts in [(0,a,2,0),(1,b,2,0),(1,a+'X',2,0),(2,b,1,0),(1,a,2,2),(2,'X710r10',2,0)]:
            assert not run(*opts,0)
        live = run(1,a,2,0,1)
        assert run(1,'X710M164',2,0,1)==live
        assert not run(2,'X710M164',2,0,0)
        assert run(1,build.PAIRED,2,0,1)==live
        assert run(1,build.BOARD,2,0,1)==live
        for xi in (5,6):
            assert run(1,build.INPUT,2,0,1,xi=xi)==live
            assert not run(1,build.INPUT,2,1,0,xi=xi)
            for old_tag in ('X710M168','X710M169','X710M161'):
                assert not run(1,old_tag,2,0,0,xi=xi)
        assert not run(1,build.INPUT,2,0,0)
        assert not run(1,build.BOARD,2,1,0)
        for opts in [(2,build.PAIRED,2,0),(1,build.PAIRED,2,1),(1,build.PAIRED,1,0),(1,build.PAIRED+'X',2,0)]:
            assert not run(*opts,0)
        wide=tomllib.loads(build.menu_from(old,bands=True,io_probe=True,paired=True).decode())
        entry=wide['entry'][0]
        result=analyze.analyze(capture(entry,live+'[display xs2] 7 0 0 0 0 7 0\n'),wide)
        assert result['bands']['records']==result['display_sync']['paired_frames']==7
        assert not result['display_sync']['fallback_frames']
        timing=cadence.measure(result,1)
        assert timing['records']==7 and timing['mismatching_frames']==1
        assert timing['elapsed_us']==result['bands']['events'][-1]['start_us']-result['bands']['events'][0]['start_us']
        assert timing['copy_starts_per_s']==6000000/timing['elapsed_us']
        assert 0<timing['write_wall_fraction']<1
        for bad in ((1,1),(1,8),(0,7)):
            try:
                cadence.measure(result,*bad)
            except ValueError:
                pass
            else:
                raise AssertionError('invalid timing range accepted')
        print('PASS copy intervals, range checks and partial last interval exclusion')
        print('PASS paired writes vs scalar across all RGB half codes, aligned, padded, base and pitch fallbacks, SHLOG counters')
        static = run(2,b,2,0,2)
        run(2,b,2,0,2,True)
        print('PASS ASan/UBSan live, disabled, 20480 and padded, alternating, nonfinite, CPU and post-write faults, hold, resume, cancel, ring wrap')
        for i,(name,rows) in enumerate([('live',live),('static',static)]):
            (output/(name+'.txt')).write_text(rows)
            result = analyze.analyze(capture(entries[i],rows),tomllib.loads(menu.decode()))
            r = result['bands']
            assert not r['internal_gaps'] and not r['malformed'] and r['mismatching_frames']==1
            if i==0:
                assert r['records']==7 and r['nonfinite_frames']==1 and r['skipped_counter']==3
                assert r['gop']['starts_in_upper_half']==3 and r['src']['starts_in_upper_half']==1
                cpu = r['events'][5]
                assert cpu['src_stride']==20480 and cpu['dst_stride']==10240 and cpu['src']['run_y'] is None
                assert cpu['cpu']['run_y']==cpu['gop']['run_y']==[0,1600] and cpu['rgb_mismatches']==0
                assert r['events'][3]['gop']['run_y']==[192,448] and not r['events'][3]['src']['run_y']
            else:
                assert r['phases']==dict(live=33,paint=1,hold=1)
                assert r['events'][13]['src'] is None and r['events'][13]['gop']['dark_mask']=='000000'
        lines = live.splitlines()
        r = analyze.band_report([lines[0]+'\n'+lines[2]+'\n[display xb1] incomplete'],a)
        assert r['internal_gaps']==1 and r['malformed']==1
        try:
            analyze.band_report([lines[0],lines[0].replace('] 7 ','] 6 '),lines[1]],a)
        except ValueError:
            pass
        else:
            raise AssertionError('conflicting sample not rejected')
        assert not analyze.band_report([],a)['records']
        pattern = (tmp/'pattern.ppm').read_bytes()
        (output/'pattern.ppm').write_bytes(pattern)
        print('PASS SHLOG001 round trip, duplicate, gaps, truncation, conflict. Pattern SHA-256',hashlib.sha256(pattern).hexdigest())


if __name__=='__main__':
    if not __debug__:
        raise RuntimeError('tests require assertions')
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('gop','old_menu','output'):
        parser.add_argument(name,type=Path)
    options = parser.parse_args()
    run_suite(options.gop.resolve(),options.old_menu.read_bytes(),options.output.resolve())
