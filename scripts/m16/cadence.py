"""Measure CPU copy start cadence in a contiguous live SHLOG window. No device I/O."""
import argparse
import json
from pathlib import Path
from statistics import median
import tomllib

from analyze import analyze, require


def distribution(samples):
    ordered = sorted(samples)
    return dict(median=median(ordered), p95=ordered[(95*len(ordered)-1)//100],
                minimum=ordered[0], maximum=ordered[-1])


def measure(report, first, last=None):
    require(report['tag'] in ('X710M163A', 'X710M164', 'X710M165', 'X710M166', 'X710M167', 'X710M168', 'X710M169', 'X710M1610', 'X710M1611', 'X710M1612', 'X710M1613', 'X710M1614', 'X710M1615', 'X710M1616'), 'expected live desktop')
    bands = report['bands']
    require(first > 0 and not bands['malformed'], 'invalid sample or range')
    last = bands['last_seq'] if last is None else last
    require(last is not None and last > first, 'need at least two copies')
    events = [r for r in bands['events'] if first <= r['seq'] <= last]
    require(len(events) == last-first+1 and all(e['seq'] == first+i and e['phase']=='live'
            for i,e in enumerate(events)), 'non-live or incomplete sequence, choose a continuous range')
    intervals = [b['start_us']-a['start_us'] for a,b in zip(events,events[1:])]
    writes = [e['write_us'] for e in events]
    reads = [e['readback_us'] for e in events]
    require(all(t > 0 and t >= w+r for t,w,r in zip(intervals,writes,reads)),
            'overlap or invalid time')
    duration = sum(intervals)
    # A start-to-start window has no complete interval after the final copy.
    result = dict(tag=report['tag'], first=first, last=last, records=len(events), elapsed_us=duration,
                  copy_starts_per_s=len(intervals)*1e6/duration,
                  write_wall_fraction=sum(writes[:-1])/duration,
                  write_us=distribution(writes), readback_us=distribution(reads),
                  start_interval_us=distribution(intervals),
                  start_intervals_over_100ms=sum(i>100000 for i in intervals),
                  mismatching_frames=sum(bool(e['rgb_mismatches']) for e in events),
                  dark_run_frames={s:sum(bool(e[s]['run_y']) for e in events) for s in ('src','cpu','gop')},
                  slot_writes={})
    for slot in sorted({e['slot'] for e in events}):
        times = [e['write_us'] for e in events if e['slot']==slot]
        result['slot_writes'][slot] = dict(count=len(times), below_20ms=sum(t<20000 for t in times),
                                           at_least_90ms=sum(t>=90000 for t in times),
                                           write_us=distribution(times))
    return result


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture',type=Path)
    parser.add_argument('menu',type=Path)
    parser.add_argument('--first',type=int,required=True,help='first included live sequence')
    parser.add_argument('--last',type=int,help='last included sequence, defaults to last retained')
    opt = parser.parse_args()
    data = analyze(opt.capture.read_bytes(),tomllib.loads(opt.menu.read_text('utf8')))
    print(json.dumps(measure(data,opt.first,opt.last),indent=2))
