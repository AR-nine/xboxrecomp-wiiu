"""Measure consecutive heartbeat intervals for one clip in SD or LAN logs."""
import argparse
from pathlib import Path
import re


def samples(lines, clip, commands, draws):
    previous = None
    stats = {}
    for line in lines:
        if line.startswith(('receiver=', 'telemetry=boot stage=telemetry.ready')):
            previous = None
            stats.clear()
        if not line.startswith(('telemetry=runtime_progress ', 'telemetry=gx2_frames ',
                                'telemetry=heartbeat ')):
            continue
        stats.update((k, int(v)) for k, v in re.findall(r'\b(\w+)=(\d+)\b', line))
        if not line.startswith('telemetry=heartbeat '):
            continue
        path = re.search(r'\bvfs_last="([^"]*)"', line)
        keys = ('elapsed_ms', 'presented', 'nv2a_accepted', 'draws_presented',
                'guest_us', 'profile_frames')
        current = None
        if path and path[1].replace('\\', '/').split('/')[-1].lower() == clip.lower():
            if all(k in stats for k in keys):
                current = tuple(stats[k] for k in keys)
        if previous and current:
            ms, count, methods, calls = (current[i] - previous[i] for i in range(4))
            if (ms > 0 and count >= 0 and methods == count * commands
                    and calls == count * draws):
                yield ms, count, current[4] * current[5], current[5]
        previous = current
        stats.clear()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('clip')
    parser.add_argument('logs', type=Path, nargs='+')
    parser.add_argument('--commands', required=True, type=int)
    parser.add_argument('--draws', required=True, type=int)
    args = parser.parse_args()
    intervals = []
    for path in args.logs:
        with path.open(encoding='utf-8-sig', errors='replace') as stream:
            intervals.extend(samples(stream, args.clip, args.commands, args.draws))
    if not intervals:
        parser.error('no complete intervals matching clip and draw signature')
    ms, frames, guest, profiled = map(sum, zip(*intervals))
    cost = str(round(guest / profiled)) if profiled else 'n/a'
    print(f'intervals={len(intervals)} frames={frames} ms={ms} fps={frames*1000/ms:.3f} guest_us={cost}')


if __name__ == '__main__':
    main()
