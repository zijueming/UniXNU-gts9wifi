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
    return summary


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture',type=Path)
    parser.add_argument('menu',type=Path)
    opt = parser.parse_args()
    data = opt.capture.read_bytes()
    print(json.dumps(analyze(data,tomllib.loads(opt.menu.read_text('utf8'))),indent=2))
