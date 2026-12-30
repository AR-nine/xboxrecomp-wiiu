"""Verify a normal controller build and a separate MEM2 pressure trace."""
import argparse
from pathlib import Path
import re


def verify(rpx, log):
    image = rpx.read_bytes()
    if not image.startswith(b'\x7fELF') or image not in rpx.with_suffix('.wuhb').read_bytes():
        raise ValueError('WUHB does not contain this RPX')
    elf = rpx.with_suffix('.elf').read_bytes()
    if b'xr-test-input' in elf or b'telemetry=mem2_pressure held_mib=' in elf:
        raise ValueError('test fixture in release ELF')
    if not re.search(r'telemetry=mem2_pressure held_mib=512\b', log):
        raise ValueError('no 512 MiB reservation')
    draw = next(line for line in log.splitlines() if 'telemetry=gx2_first_draw n=1 ' in line)
    fields = dict(re.findall(r'(\w+)=([^ ]+)', draw))
    if int(fields['fmt'], 16) != 0x1a:
        raise ValueError('expected RGBA8 first draw')
    for key in ('vs', 'ps', 'fetch'):
        size = int(fields[key + '_alloc'])
        if (int(fields[key + '_addr'], 0) % 256 or size % 256
                or size < max(256, int(fields[key]))):
            raise ValueError(key)
    for key in ('vb', 'ib', 'tex'):
        if int(fields[key], 0) % int(fields[key + '_align']):
            raise ValueError(key)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('rpx', type=Path)
    parser.add_argument('pressure_log', type=Path)
    args = parser.parse_args()
    verify(args.rpx, args.pressure_log.read_text(encoding='utf-8-sig', errors='replace'))
    print('release and pressure checks passed')
