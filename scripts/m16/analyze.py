"""Read local SM-X710 SHLOG001 v5 captures. Does not talk to a device."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import tomllib

B = 4096


def require(condition, label):
    if not condition:
        raise ValueError(label)


def decode(data):
    require(len(data) == 32*1024*1024, 'expected the 32 MiB log window')
    h = struct.unpack_from('<8sIIQQ14I', data)
    require(h[:3] == (b'SHLOG001', 5, 168) and h[4] == 31026944, 'unexpected header or LBA')
    blocks, first, n, used, start, units, cap, count, uptime, rounds, errors, gpt, last, state = h[5:]
    require((blocks,first,n,start,units,cap) == (8192,1,32,33,16,509), 'unexpected log geometry')
    tag = data[88:120].split(b'\0',1)[0].decode('ascii')
    mode, resyncs, head = struct.unpack_from('<IIQ',data,148)
    require(mode in (0,1) and used <= n*B and (not mode or used == min(head,n*B)), 'inconsistent message ring')
    ring = data[first*B:(first+n)*B]
    pos = (head-used) % len(ring) if mode else 0
    msg = (ring+ring)[pos:pos+used].decode('utf8','replace')
    rows = []
    for i in range(max(count-cap,0),count):
        at = (start+(i%cap)*units)*B
        row = data[at:at+units*B].split(b'\0',1)[0].decode('utf8','replace')
        require(re.match(r'^#slot '+str(i)+r' t=\d+s tag='+re.escape(tag)+r'(\s|$)',row),
                f'stale or mixed snapshot {i}')
        rows.append(row)
    require(rows, 'no committed snapshots')
    summary = dict(tag=tag, boot_id=h[3], log_sha256=hashlib.sha256(data).hexdigest(),
                   log_uptime_s=uptime, snapshots_retained=len(rows), slots_written=count,
                   log_write_errors=errors, log_state=state, gpt_checks=[gpt,last],
                   message_ring_wrapped=bool(mode and head>len(ring)), resyncs=resyncs)
    return summary, msg, rows


def band_report(rows, tag):
    """Decode the driver's address-free, newest-first ring across overlapping snapshots."""
    samples = {}
    missed = malformed = 0
    for row in rows:
        for line in row.splitlines():
            if not line.startswith('[display xb1]'):
                continue
            try:
                parts = line.split()[2:]
                if len(parts) != 15:
                    raise ValueError('length')
                seq, t, phase, slot, ss, ds, write, read, invalid, diff = map(int, parts[:10])
                mask, losses = int(parts[10],16), int(parts[14])
                if not (0 < seq < 2**32 and 0 <= t < 2**64 and phase in (1,2,3) and 0 <= slot <= 4
                        and 20480 <= ss < 2**32 and 10240 <= ds < 2**32 and not (ss%8 or ds%4)
                        and 0 <= write < 2**32 and 0 <= read < 2**32 and 0 <= losses < 2**32
                        and 0 <= invalid <= 600 and 0 <= diff <= 600 and 0 <= mask < 2**24
                        and bool(mask) == bool(diff) and not (phase == 3 and write)
                        and not (tag != 'X710M163B' and phase != 1)):
                    raise ValueError('fields')
                event = dict(seq=seq, start_us=t, phase=('live','paint','hold')[phase-1],
                             slot=slot, src_stride=ss, dst_stride=ds, write_us=write, readback_us=read,
                             nonfinite=invalid, rgb_mismatches=diff, mismatch_mask=f'{mask:06x}')
                for name, packed in zip(('src','cpu','gop'),parts[11:14]):
                    dark, first, end = packed.split('/')
                    dark, first, end = int(dark,16), int(first), int(end)
                    if not (0 <= dark < 2**24 and (first == end == 0 or 0 <= first < end <= 1600)
                            and all(y % (8 if y < 800 else 16) == 0 for y in (first,end))):
                        raise ValueError('grid')
                    if phase != 1 and name != 'gop':
                        if dark or first or end:
                            raise ValueError('unexpected hold data')
                        event[name] = None
                    else:
                        event[name] = dict(dark_mask=f'{dark:06x}', run_y=[first,end] if end else None)
            except ValueError:
                malformed += 1
                continue
            require(seq not in samples or samples[seq] == event, f'conflicting band sample {seq}')
            samples[seq] = event
            missed = max(missed, losses)
    records = [samples[k] for k in sorted(samples)]
    # The first retained sequence can be >1 after either ring wraps.
    gaps = sum(b['seq']-a['seq']-1 for a,b in zip(records,records[1:]))
    result = dict(has_samples=bool(records), records=len(records), internal_gaps=gaps, skipped_counter=missed, malformed=malformed,
                  first_seq=records[0]['seq'] if records else None, last_seq=records[-1]['seq'] if records else None,
                  phases={p:sum(r['phase']==p for r in records) for p in ('live','paint','hold')},
                  mismatching_frames=sum(bool(r['rgb_mismatches']) for r in records),
                  nonfinite_frames=sum(bool(r['nonfinite']) for r in records))
    for name in ('src','cpu','gop'):
        runs = [(r['seq'],r[name]['run_y']) for r in records if r[name] and r[name]['run_y']]
        result[name] = dict(dark_run_frames=len(runs), starts_in_upper_half=sum(y[0]<800 for _,y in runs),
                            longest=max(runs,key=lambda item:item[1][1]-item[1][0],default=None))
    result['events'] = records
    return result


COMBINED_TAGS = ('X710M164','X710M165','X710M166')
IO_TAGS = ('X710IOP','X710IOI','X710IOE')
TOUCH = ('pending','map-failed','clock-gated','wrong-pinmux','wrong-protocol','timing-missing',
         'engine-busy','ready-for-id','transfer-failed','invalid-id','id-read','id-mismatch',
         'capturing','bad-packet','capture-finished','controller-not-restored','desktop-timeout')
WIFI = ('pending','map-failed','domain-off','clock-gated','pins-inactive','link-down',
        'config-window-unavailable','no-endpoint','unexpected-endpoint','target-endpoint')
IO_FIELDS = ('mode touch wifi touch_clock_off wifi_clock_off wifi_domains wifi_pins irq_levels '
             'geni_protocol device_id pci_dword link_status error batches presses moves releases '
             'peak_contacts other_events first_raw_quadrant').split()


def gate_report(line):
    tokens=line.split()
    require(len(tokens)==17 and all(s.isascii() and s.isdigit() and len(s)<=3 for s in tokens),
            'bad gate report')
    stage,*values=map(int,tokens)
    require(stage in (1,2,3),'bad observation stage')
    def sample(v):
        require(all(a<=limit for a,limit in zip(v,(1,31,63,255,31,63,3,31))),'gate fields out of range')
        valid,tv,wv,mux,to,wo,dom,pins=v
        if not valid:
            require(not any(v),'invalid gate read has data')
            return None
        return dict(touch_votes=tv,wifi_votes=wv,mux_44_45=[mux&15,mux>>4],
                    touch_clock_off=to,wifi_clock_off=wo,wifi_domains=dom,wifi_pins=pins)
    early=sample(values[:8])
    late=sample(values[8:])
    require(stage!=1 or late is None,'premature late observation')
    return dict(stage=('pending','initial','transfer-threshold','timeout')[stage],early=early,late=late)


def board_report(line, late, version=1):
    tokens=line.split()
    require(version in (1,2) and len(tokens)==(10 if version==2 else 8) and all(x.isascii() and x.isdigit() and len(x)<=4 for x in tokens),
            'bad board report')
    db,found,valid,outputs,levels,hw,t,w=map(int,tokens[:8])
    known,latch=map(int,tokens[8:]) if version==2 else (0,0)
    require(not (known&~(outputs&0x48)) and not (latch&~known),'invalid GPIO readback')
    require(1<=db<=5 and 0<=found<1024 and (db==5 or not found) and valid in (0,1) and
            outputs<512 and levels<512 and hw<4 and (valid or not (outputs or levels or hw)),
            'invalid inventory')
    pins=(44,45,25,80,81,82,94,95,96)
    names=('ldob12','ldob14','ldob15','smpg2','smpe4','smpg6','smpg4','smpg5','ldoe1','ldoe3')
    why=('unknown','rail-not-listed','missing-vote','clock-off','pin-mux','output-enabled',
         'domain-off','enable-or-reset','line-low')
    def selected(mask,items):
        return [item for i,item in enumerate(items) if mask&(1<<i)]
    expected_t=expected_w=1
    if db==5 and late and valid:
        expected_t=sum(bit for bit,missing in ((2,found&3!=3),(4,late['touch_votes']!=31),
            (8,late['touch_clock_off']),(16,late['mux_44_45']!=[1,1]),(32,outputs&7),(256,levels&3!=3)) if missing)
        expected_w=sum(bit for bit,missing in ((2,found&0x37c!=0x37c),(4,late['wifi_votes']!=63),
            (8,late['wifi_clock_off']),(64,late['wifi_domains']!=3),(128,late['wifi_pins']&9!=9)) if missing)
    require((t,w)==(expected_t,expected_w),'inconsistent board blockers')
    # Board bits 3/6 are GPIO 80/94. The gates word uses a different layout.
    # A missing comparison must never look like matched input and latch.
    return dict(format=version, gpio_sample_valid=bool(valid),
                wifi_gpio_compared=selected(known,pins) if valid and version==2 else None,
                wifi_gpio_latch_high=selected(latch,pins) if known else None,
                wifi_gpio_disagreement=selected((latch^levels)&known,pins) if known else None,
                database=('none','map-error','allocation-error','invalid','alias','parsed')[db],
                resources=selected(found,names) if db==5 else None,
                gpio_outputs=selected(outputs,pins) if valid else None,
                gpio_inputs_high=selected(levels,pins) if valid else None,
                hw_gating=selected(hw,('M_AHB','S_AHB')) if valid else None,
                touch_blockers=selected(t,why),wifi_blockers=selected(w,why),
                rails_enabled_verified=False)


def io_report(rows, tag, args):
    mode = 1 if tag in COMBINED_TAGS else IO_TAGS.index(tag)+1
    tokens = args.split()
    require([s for s in tokens if s.startswith('xi=')] == [f'xi={mode}'], 'I/O menu mode mismatch')
    require([t for t in tokens if t.startswith('xb=')]==(['xb=1'] if tag in COMBINED_TAGS else []), 'wrong display path')
    require(not {'touch','wifi','bluetooth','swipe','touch-hid'}.intersection(t.split('=')[0] for t in tokens),
            'conflicting board probe')
    ids = [s[3:] for s in tokens if s.startswith('ti=')]
    require((mode != 3 and not ids) or (mode == 3 and len(ids)==1 and ids[0].isdigit()
                                          and 0<int(ids[0])<65535), 'invalid configured touch ID')
    last = None
    count = 0
    for row in rows:
        reports = [s for s in row.splitlines() if s.startswith(('[x710 io1]','[x710 io2]'))]
        require(len(reports)<=1, 'duplicate I/O report')
        if not reports:
            continue
        base,separator,gates=reports[0].partition(' gates1 ')
        words = base.split()[2:]
        v2=reports[0].startswith('[x710 io2]')
        require(len(words)==len(IO_FIELDS)+(3 if v2 else 0) and all(w.isascii() and w.isdigit() and len(w)<=10 for w in words),
                'malformed I/O report')
        r = dict(zip(IO_FIELDS,map(int,words)))
        require(max(r.values())<=0xffffffff and r['mode']==mode and r['touch']<len(TOUCH) and
                r['wifi']<len(WIFI) and r['touch_clock_off']<32 and r['wifi_clock_off']<64 and
                r['wifi_domains']<=3 and r['wifi_pins']<32 and r['irq_levels']<=3 and
                r['geni_protocol']<=255 and r['link_status']<=65535 and r['device_id']<=65535 and
                r['peak_contacts']<=10 and r['first_raw_quadrant']<=4 and r['batches']<=1500,
                'invalid I/O fields')
        if v2:
            sample,off,mux=map(int,words[-3:])
            require(sample<=1 and off<=1 and mux<=65535 and (sample or not (off or mux)), 'bad BT observation')
            r['bluetooth']=dict(sampled=bool(sample),uart14_clock_off=bool(off) if sample else None,
                bt_enable=(r['wifi_pins']>>1)&1 if sample else None,shared_control=(r['wifi_pins']>>2)&1 if sample else None,
                mux_76_79=[(mux>>(4*i))&15 for i in range(4)] if sample else None,hci_verified=False)
        if separator:
            require(tag in ('X710M165','X710M166') and v2,'unexpected gate sample')
            version=2 if ' board2 ' in gates else 1
            values,suffix,board=gates.partition(f' board{version} ')
            r['gates']=gate_report(values)
            complete=r['gates']['stage']!='initial'
            require(bool(suffix)==(tag=='X710M166' and complete),'unexpected or missing board sample')
            if suffix:
                r['board']=board_report(board,r['gates']['late'],version)
        if tag=='X710M166' and last:
            if 'board' in last:
                require(r==last,'changed or regressed final board sample')
            if 'gates' in last:
                require('gates' in r and last['gates']['early']==r['gates']['early'],
                        'changed or missing initial gate sample')
        pci = r['pci_dword']
        valid_vendor = (pci & 65535) not in (0,65535)
        expected_state = 9 if pci==0x110317cb else 8 if valid_vendor else 7
        if r['wifi']>=7:
            require(r['wifi']==expected_state and r['wifi_domains']==3 and r['wifi_clock_off']==0
                    and r['wifi_pins']&9==9, 'inconsistent Wi-Fi target')
        else:
            require(not pci, 'unexpected endpoint read')
        require(mode>1 or (r['touch']<=7 and not r['device_id']), 'unexpected active touch test')
        require(mode==3 or not any(r[k] for k in IO_FIELDS[13:]), 'unexpected touch counters')
        if r['touch'] in (10,12,13,14):
            require(r['device_id'] not in (0,65535) and r['geni_protocol']==3, 'invalid STM evidence')
        if r['touch']==10:
            require(mode==2, 'unexpected chip identification')
        if r['touch'] in (12,13,14):
            require(mode==3 and r['device_id']==int(ids[0]), 'unconfirmed touch capture')
        if last:
            require(all(r[k]>=last[k] for k in IO_FIELDS[13:]), 'I/O counters went backwards')
        count+=1
        last=r
    result = dict(snapshots=count, touch_hid_verified=False, wifi_online_verified=False)
    if last:
        pci=last['pci_dword']
        last['pci_id'] = f'{pci&65535:04x}:{pci>>16:04x}' if last['wifi'] in (8,9) else None
        last['touch_status']=TOUCH[last['touch']]
        last['wifi_status']=WIFI[last['wifi']]
        last['touch_activity_seen']=bool(last['presses'] or last['moves'] or last['releases'])
    if tag=='X710M166':
        final=last and last.get('board')
        phase='missing' if not last else 'no-gates' if 'gates' not in last else last['gates']['stage']
        valid=bool(final and final['database']=='parsed' and final['gpio_sample_valid']
                   and last['gates']['early'] and last['gates']['late'])
        # Completeness describes telemetry only. A timeout is never proof of desktop activity.
        result.update(board_stage=phase, board_sample_complete=bool(final), board_sample_valid=valid)
    result['last']=last
    return result


def line_report(encoded, code, err, retry):
    '''Validate the ordered samples from the GPIO identification worker.'''
    marks, point, failure = encoded.groups()
    point = int(point)
    before, configured, settled, guard = marks
    valid = '569a'  # both pins readable, low or high
    invalid = '7bdef'
    require((point == 0) == (failure == '0'), 'missing or unexpected failed sample')
    if point:
        require(failure != 'a' or point == 4, 'idle lines reported as a line failure')
    if code == 29:
        require(marks == '0000' and not point and not err and not retry, 'engine already in use')
    elif code == 30:
        require(before != '0' and marks[1:] == '000' and not point and not err and not retry,
                'bad pin acquisition record')
    else:
        require(before in valid and configured != '0', 'missing GPIO acquisition samples')
        if point == 1:
            require(configured in invalid and failure == configured and marks[2:] == '00' and not retry,
                    'inconsistent post-configuration refusal')
        else:
            require(configured in valid and settled != '0' and guard != '0', 'incomplete guard samples')
            if point == 2:
                require(settled == guard and not retry, 'unexpected initial guard samples')
            elif point == 3:
                require(settled == 'a' and retry < 2, 'unexpected retry guard samples')
            elif point == 4:
                require(code == 36 and err == 5 and failure == guard and retry < 2 and
                        (settled == 'a' or (settled == guard and not retry)), 'unexpected owner change')
            else:
                require(settled == guard == 'a', 'transfer without two released lines')
            if point in (2, 3) and guard != 'a':
                require(failure == guard, 'incorrect rejected guard sample')
        require((code == 31) == (point in (1, 2, 3)) and (code != 31 or err == 1),
                'line refusal inconsistent with stage')
        require((code == 32 and err == 1) == (point == 5), 'bad ID transfer idle report')
    states = ('not-sampled', 'low', 'high', 'invalid')
    def pair(digit):
        bits = int(digit, 16)
        return dict(sda44=states[bits & 3], scl45=states[bits >> 2])
    keys = ('before_mux', 'configured', 'settled', 'last_guard', 'failed_sample')
    samples = dict(zip(keys, map(pair, marks + failure)))
    return dict(line_samples=samples, line_check=('none', 'configured-invalid', 'settle', 'retry',
                                                  'ownership', 'id-transfer')[point])


def rail_sample(token):
    raw = int(token,16)
    if raw >> 8 == 0xffffff:
        reason=raw & 255
        errors=('','core-map','version','count','missing','duplicate','observer-map','timeout',
                'bus-error','wrong-type','unstable','remapped','invalid','not-sampled')
        require(0 < reason < len(errors),'unknown SPMI failure')
        return dict(valid=False,reason=errors[reason])
    en,st,value=raw>>24,(raw>>16)&255,raw&65535
    require(en!=255 and st!=255 and value!=65535,'invalid rail read')
    return dict(valid=True,enable_raw=en,sw_enable=bool(en&128),status_raw=st,
                status_bit7=bool(st&128),setpoint_raw=value,no_enable_bits=not bool((en&143) or (st&128)))


def power_report(match,code,path,retry,err,suffix,init=None):
    values=match.groups()
    rails=[rail_sample(v) for v in values[:4]]
    seq=values[4]
    state=dict(ldo_before=dict(l12b=rails[0],l14b=rails[1]))
    if init is None:  # M16.11 sampled twice, 50 ms apart, without requesting either rail.
        off=any(r.get('no_enable_bits',False) for r in rails[2:])
        require(off==(code==38),'inconsistent rail guard')
        if off:require(path==0 and not err,'rail stop after bus activation')
        state['ldo_after_50ms']=dict(l12b=rails[2],l14b=rails[3])
    else:
        word=int(init[1],16)
        reason,mask=word&255,(word>>8)&255
        require(reason<=20 and mask<=3,'invalid supply result or request mask')
        require(bool(reason)==(code==38),'inconsistent supply initialization result')
        mid=[rail_sample(v) for v in init.groups()[1:]]
        state.update(init_raw=word,init_error=reason,init_mask=mask,init_diag_raw=word>>16,
                     ldo_mid=dict(l12b=mid[0],l14b=mid[1]),ldo_final=dict(l12b=rails[2],l14b=rails[3]))
        if reason:
            require(not (path or retry or err) and seq=='000','I2C activity after supply refusal')
        else:
            def ready(sample,allowed):
                return (sample['valid'] and sample['sw_enable'] and sample['status_bit7']
                        and sample['setpoint_raw'] in allowed)
            require(ready(mid[0],(1800,)) and ready(rails[2],(1800,)) and ready(rails[3],(3296,3300,3304)),
                    'unconfirmed supply state before I2C')
    require(re.fullmatch(r'[1-6]{0,2}[0-9]0*',seq) and len(seq)==3,'bad ID history')
    used=seq.rstrip('0')
    require(len(used)<=retry+1 and (not retry or len(used)>=retry),'unexpected number of pairs')
    if path!=2:require(not used,'GPIO history outside GPIO path')
    if path==2 and code==28:require(used.endswith('7') and len(used)==retry+1,'incomplete signature pair')
    if code==33:require(used.endswith('8'),'missing wrong chip outcome')
    if code==32 and err==4:
        require(len(used)==retry+1 and used[-1] in '123456','missing NACK history')
        if suffix:require(int(used[-1])==3*(int(suffix[1])-1)+int(suffix[2]),'conflicting NACK history')
    if path==2 and code in (29,30):require(not used,'ID transfer before pin acquisition')
    if code==31:require(len(used)==retry or len(used)==retry+1 and used[-1] in '123456','bad line guard history')
    names=('not-started','first-write-address','first-command','first-read-address',
           'second-write-address','second-command','second-read-address','matched-pair','wrong-signature','bus-error')
    state['gpio_pairs']=[names[int(i)] for i in used]
    return state


def fifo_report(evt):
    meta,progress=(int(q,16) for q in evt.groups())
    command=meta>>24
    error=(meta>>20)&15
    delay=(meta>>16)&15
    length=(progress>>16)&4095
    done=progress&65535
    count=progress>>28
    require(command in (0x60,0x61) and 1<=error<=6 and delay<=3 and count<=2 and
            0<length<=496 and length%16==0 and (command!=0x60 or length==16) and
            done<=length,'invalid FIFO failure')
    return dict(command=hex(command), fault=error, delay=('none','SCL','byte','end')[delay],
                stop_ok=bool(meta&32768), elapsed_ms=meta&32767,
                requested_bytes=length, completed_bytes=done, clears=count)


def touch_report(mask, code, menu_id, route, previous, fixed=False, direct=False):
    """Decode cumulative milestones, without inferring any desktop response."""
    # M16.16 goes from scan to finger to press without recording either corner.
    # A release and a drag can occur in either order across multiple presses.
    allowed=(0,1,3,0x13,0x33,0x53,0x73) if fixed else (0,1,3,7,15,31,63,95,127)
    require(mask in allowed and (mask & previous)==previous,
            'invalid or regressing touch milestones')
    require(not mask or (menu_id=='control' and code!=38), 'touch activity outside pointer mode')
    if mask:
        require(route['path']=='geni-fifo' or
                (route['path']=='gpio-i2c' and route['gpio_pairs'][-1:]==['matched-pair']),
                'scan without chip identification')
    # The worker can add flags between sampling the stage and the mask.
    if fixed:
        require(code not in (16,37),'calibration stage in direct mode')
        pointer=route['pointer_started']
        require(not direct or (mask&1 and pointer and code!=14),'direct mode without scan or pointer')
        require(code!=17 or direct,'active without a fixed orientation')
        # The scan flag can be sampled before direct=2. A missing HID device
        # can still observe a finger, but cannot issue pointer reports.
        require(mask<=1 or direct or (mask==3 and code==14 and not pointer),
                'finger activity without direct mode or no-hid evidence')
    else:
        minimum={16:1,37:3,17:15}.get(code,0)
        require((mask & minimum)==minimum,'missing touch milestones for input stage')
    return dict(touch_mask=mask, scan_succeeded=bool(mask&1), finger_seen=bool(mask&2),
                first_corner_accepted=bool(mask&4), calibration_complete=bool(mask&8),
                press_submitted=bool(mask&16), release_submitted=bool(mask&32),
                drag_submitted=bool(mask&64))


def analyze(data, menu):
    summary, msg, rows = decode(data)
    lines = {m.groups() for row in rows for m in re.finditer(
        r'(?m)^\[cmdline\] len=(\d+) autoreset=\S+ tail=([^\n]+)',row)}
    require(len(lines)==1, 'ambiguous or unavailable boot arguments')
    length, tail = lines.pop()
    choices = [e for e in menu['entry'] if e['type']=='xnu' and len(e['args'].encode()) == int(length)
               and e['args'][-80:]==tail and 'build-tag='+summary['tag'] in e['args'].split()]
    require(len(choices)==1, 'need exact boot menu and unique tag/length/tail match')
    last = rows[-1]
    stats = re.search(r'(?m)^\[swap stats\] .*?copy (\d+) blank (\d+) flips (\d+)',last)
    gpu = re.search(r'(?m)^\[gpu ibs\] submissions=(\d+)',last)
    prepare = re.search(r'(?m)^prepare calls=(\d+)',last)
    events = [{'timestamp_s':float(t),'pid':int(pid),'status':status}
              for t,pid,status in re.findall(r'(?m)^\[\s*(\d+\.\d+)\]:[^\n]*?unixnu-exit: WindowServer\[(\d+)\] status=(\S+)',msg)]
    timeline = sorted({(int(i),float(t)) for row in rows for i,t in re.findall(r'(?m)^W(\d+) t=([\d.]+)s ',row)})
    summary.update(menu_id=choices[0]['id'], menu_default=menu['boot']['default'], cmdline_bytes=int(length),
                   cmdline_tail=tail, snapshots_with_no_prepare=sum('prepare calls=0 ' in row for row in rows),
                   prepare_calls=int(prepare[1]) if prepare else None,
                   gpu_submissions=int(gpu[1]) if gpu else None,
                   swap_copy_blank_flip=list(map(int,stats.groups())) if stats else None,
                   first_retained_swap=timeline[0] if timeline else None,
                   last_retained_swap=timeline[-1] if timeline else None,
                   windowserver_exits_retained=len(events), exits=events,
                   panel_off_messages_retained=msg.count('sheng backlight: display off, panel dark'),
                   visible_screen_verified=False)
    if summary['tag'] in ('X710M163A','X710M163B'):
        mode = 'xb=1' if summary['tag'].endswith('A') else 'xb=2'
        require({mode,'dpu-scanout=0','fb-half=2','log-display=1'} <= set(choices[0]['args'].split()),
                'menu does not select the M16.3 probe')
        summary['bands'] = band_report(rows, summary['tag'])
    with_cal=summary['tag']=='X710M1615'
    with_direct=summary['tag']=='X710M1616'
    with_fifo=with_direct or with_cal or summary['tag']=='X710M1614'
    with_touch=with_fifo or summary['tag']=='X710M1613'
    with_init=with_touch or summary['tag']=='X710M1612'
    with_power=with_init or summary['tag']=='X710M1611'
    with_lines=with_power or summary['tag']=='X710M1610'
    with_retries=with_lines or summary['tag']=='X710M169'
    current=with_retries or summary['tag']=='X710M168'
    trial=current or summary['tag']=='X710M167'
    route={}
    if current:
        require(summary['menu_id'] in ('control','chip'),'bad input2 menu id')
    if trial:
        names=('missing','waiting','no-display','map-error','no-board','in-use','no-clock','no-protocol',
               'no-timing','mux-failed','lines-low','busy','no-answer','wrong-chip','no-hid','no-scan',
               'calibrate','active','read-failed','bad-frame','hid-failed','restore-failed','stopped',
               'revision-unreadable','protocol-mismatch','interface-unreadable','fifo-disabled',
               'prepare-rejected')
        if current:
            names+=('identified','wire-engine-busy','wire-pins-busy','wire-lines-low','wire-id-failure',
                    'wire-wrong-chip','wire-scan-failure','wire-read-failure','wire-lost-owner','event-received')
        if with_power:names+=('rail-inactive',)
        observed_protocol=None
        chip_result=None
        touch_mask=cal_mask=0
        direct_seen=False
        stages=[]
        for row in rows:
            reports=[s for s in row.splitlines() if s.startswith('[x710 ')]
            require(len(reports)<=1,'multiple input records')
            if reports:
                line=reports[0]
                if current:
                    evt=re.search(r' evt=([0-9a-f]{8})\.([0-9a-f]{8})$',line)
                    if evt:line=line[:evt.start()]
                    direct=line.endswith(' direct=2')
                    if direct:line=line.removesuffix(' direct=2')
                    cal=re.search(r' cal=([0-9a-f]{2})$',line)
                    if cal:line=line[:cal.start()]
                    touch=re.search(r' touch=([0-9a-f]{2})$',line)
                    if touch:line=line[:touch.start()]
                    init=re.search(r' init=([0-9a-f]{8}) mid=([0-9a-f]{8})\.([0-9a-f]{8})$',line)
                    if init:line=line[:init.start()]
                    power=re.search(r' pwr=([0-9a-f]{8})\.([0-9a-f]{8})/([0-9a-f]{8})\.([0-9a-f]{8}) tries=([0-9]{3})$',line)
                    if power:line=line[:power.start()]
                    levels=re.search(r' lines=([05679abdef]{4}) check=([0-5]) fail=([05679abdef])$',line)
                    if levels:line=line[:levels.start()]
                    retry=re.search(r' retries=([12])$',line)
                    if retry:line=line[:retry.start()]
                    suffix=re.search(r' idtry=([12]) nack=([123])$',line)
                    if suffix:line=line[:suffix.start()]
                    detail=re.fullmatch(r'\[x710 input2\] ([1-9][0-9]?) path=([012]) err=([0-6]) proto=([0-9]{1,3}) hid=([0-9]{1,2}) busy=([0-9]{1,2}) cleanup=([01])',line)
                    require(detail,'bad input2 status format')
                    code,path,err,proto,flags,busy,cleanup=map(int,detail.groups())
                    require(flags<=63 and busy<=63 and (code==24 or proto==0),'bad input details')
                    require(summary['menu_id']!='chip' or (not flags and code not in (14,15,16,17,18,19,20,34,35,37)),'input during ID test')
                    require(code!=28 or summary['menu_id']=='chip','unexpected ID-only stop')
                    route=dict(path=('pending','geni-fifo','gpio-i2c')[path],
                               wire_error=('ok','not-idle','timeout','contention','nack','ownership','invalid')[err],
                               busy_mask=busy,cleanup_failed=bool(cleanup),hid_flags=flags,
                               driver_loaded=bool(flags&1),pointer_started=bool(flags&2),shortcut_started=bool(flags&4),
                               pointer_submitted=bool(flags&8),shortcut_submitted=bool(flags&16),shortcut_failed=bool(flags&32))
                    if retry:
                        require(with_retries and path==2 and code!=1,
                                'unexpected GPIO ID retry count')
                        route['id_retries']=int(retry[1])
                    require(bool(levels)==(with_lines and path==2 and code!=1),'unexpected or missing line samples')
                    if with_lines and 29<=code<=36:
                        require(path==2,'wire stage outside GPIO path')
                    if levels:
                        route.update(line_report(levels,code,err,route.get('id_retries',0)))
                    require(bool(power)==(with_power and code not in (1,2)),'missing or unexpected rail data')
                    require(bool(init)==(with_init and code not in (1,2)),'missing or unexpected supply result')
                    require(bool(touch)==(with_touch and code not in (1,2)),'missing or unexpected touch milestones')
                    require(not direct or (with_direct and touch),'unexpected direct mode')
                    require(not direct_seen or direct,'lost direct mode')
                    direct_seen=direct
                    if init and code==38:
                        require(not (busy or cleanup or flags),'supply refusal with input or cleanup activity')
                    if power:route.update(power_report(power,code,path,route.get('id_retries',0),err,suffix,init))
                    if touch:
                        route.update(touch_report(int(touch[1],16),code,summary['menu_id'],route,touch_mask,
                                                  with_direct,direct))
                        if with_direct:route['direct_rotation']=2 if direct else None
                        touch_mask=route['touch_mask']
                    if cal:
                        bits=int(cal[1],16)
                        require(with_cal and touch and touch_mask&1 and bits and
                                summary['menu_id']=='control' and (bits&cal_mask)==cal_mask,
                                'unexpected or regressing calibration diagnostics')
                        cal_mask=bits
                        labels=('mixed','unexpected-c2','overlap','movement','too-short',
                                'too-long-or-expired','outside-corner','same-corner')
                        route.update(calibration_mask=bits,
                                     calibration_flags=[t for i,t in enumerate(labels) if bits&(1<<i)])
                    elif reports:
                        require(not cal_mask,'lost calibration diagnostics')
                    if evt:
                        require(with_fifo and touch and touch_mask&1 and path==2 and
                                summary['menu_id']=='control','unexpected event failure')
                        route['last_fifo_fault']=fifo_report(evt)
                    if with_retries and summary['menu_id']=='chip':
                        if code==28:
                            require(path in (1,2) and not (err or busy or cleanup),'inconsistent ID success')
                        if code==32 and err==4:
                            require(suffix and route.get('id_retries')==2,'incomplete GPIO ID NACK detail')
                        # A completed ID-only worker cannot transition to another result.
                        require(chip_result is None or chip_result==reports[0],'changed terminal ID report')
                        if code!=1:chip_result=reports[0]
                    if suffix:
                        require(with_retries and summary['menu_id']=='chip' and
                                (code,path,err,proto,flags,busy)==(32,2,4,0,0,0),
                                'unexpected GPIO ID NACK detail')
                        route.update(id_attempt=int(suffix[1]),
                                     nack_at=('address-write','id-command','address-read')[int(suffix[2])-1])
                    line=f'[x710 input1] {code}'+(f' proto={proto}' if code==24 else '')
                m=re.fullmatch(r'\[x710 input1\] ([1-9][0-9]?)(?: proto=(0|[1-9][0-9]{0,2}))?',line)
                require(m and int(m[1])<len(names),'malformed input stage')
                v=names[int(m[1])]
                require((m[2] is not None)==(v=='protocol-mismatch'),'unexpected or missing protocol')
                if m[2] is not None:
                    proto=int(m[2])
                    require(0<=proto<=255 and proto!=3 and observed_protocol in (None,proto),'invalid GENI protocol')
                    observed_protocol=proto
                if not stages or v!=stages[-1]:stages.append(v)
        summary['input_trial']=dict(stages=stages,last=stages[-1] if stages else 'missing',
                                    desktop_response_verified=False,keyboard_verified=False)
        if current:summary['input_trial'].update(route)
        if observed_protocol is not None:
            summary['input_trial']['observed_protocol']=observed_protocol
    if summary['tag'] in COMBINED_TAGS or trial:
        want=('xi=6' if summary['menu_id']=='chip' else 'xi=5') if current else ('xi=4' if trial else 'xi=1')
        require({'dpu-scanout=0','fb-half=2','log-display=1','xb=1',want}<=set(choices[0]['args'].split()),
                'inconsistent combined mode')
        summary['bands']=band_report(rows,summary['tag'])
        paired=trial or summary['tag'] in ('X710M165','X710M166')
        prefix='[display xs2] ' if paired else '[display xs1] '
        fields=('ready','deferred','resumed','timeout','unavailable')
        if paired:
            fields+=('paired_frames','fallback_frames')
        summary['display_sync']=None
        for row in rows:
            lines=[line for line in row.splitlines() if line.startswith('[display xs')]
            if not lines:
                continue
            require(len(lines)==1 and lines[0].startswith(prefix),'unexpected sync report')
            values=lines[0][len(prefix):].split()
            require(len(values)==len(fields) and all(x.isascii() and x.isdigit() and len(x)<=10 and
                    int(x)<2**32 for x in values),'invalid fence summary')
            summary['display_sync']=dict(zip(fields,map(int,values)))
    if summary['tag'] in IO_TAGS or summary['tag'] in COMBINED_TAGS:
        summary['io'] = io_report(rows,summary['tag'],choices[0]['args'])
    return summary


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture',type=Path)
    parser.add_argument('menu',type=Path)
    opt = parser.parse_args()
    data = opt.capture.read_bytes()
    print(json.dumps(analyze(data,tomllib.loads(opt.menu.read_text('utf8'))),indent=2))
