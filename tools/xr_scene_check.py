"""Check frame delivery during visual inspection of a single SD trace."""
import argparse
from pathlib import Path
import re


def check(lines, markers):
    pending = list(markers)
    previous = None
    frames = 0
    stalls = 0
    for line in lines:
        if pending and pending[0].casefold() in line.casefold():
            pending.pop(0)
        if not line.startswith(('telemetry=heartbeat ', 'telemetry=gx2_frames ')):
            continue
        fields = {k: int(v) for k, v in re.findall(r'\b(\w+)=(\d+)\b', line)}
        for key in ('nv2a_rejected', 'pb_rejected', 'render_errors', 'dropped', 'rejected'):
            if fields.get(key):
                raise ValueError(f'{key}={fields[key]}')
        if pending or 'presented' not in fields:
            continue
        n = fields['presented']
        if previous is not None:
            if n < previous:
                raise ValueError('presentation counter reset')
            frames += n - previous
            stalls += n == previous
        previous = n
    if pending:
        raise ValueError(f'missing ordered marker {pending[0]}')
    if not frames:
        raise ValueError('no presentation progress after final marker')
    return frames, stalls


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('trace', type=Path)
    parser.add_argument('markers', nargs='+')
    args = parser.parse_args()
    with args.trace.open(encoding='utf-8-sig', errors='replace') as stream:
        frames, stalls = check(stream, args.markers)
    print(f'presented_delta={frames} stalled_heartbeats={stalls}')
