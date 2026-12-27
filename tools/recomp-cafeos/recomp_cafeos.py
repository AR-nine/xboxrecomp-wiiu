"""Invoke a compatible, already patched external generator in CafeOS mode."""
import argparse
from pathlib import Path
import subprocess
import sys

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('upstream', type=Path, help='Root of the patched xboxrecomp checkout')
parser.add_argument('args', nargs=argparse.REMAINDER, help='Generator args (use absolute paths)')
ns = parser.parse_args()
root = ns.upstream.resolve()
entry = root / 'tools' / 'recomp' / '__main__.py'
if not entry.is_file() or '--cafeos-tls' not in entry.read_text(encoding='utf-8'):
    parser.error('compatible patched upstream tools.recomp not found; see README.md')
args = ns.args
if '--cafeos-tls' not in args:
    args = [*args, '--cafeos-tls']
raise SystemExit(subprocess.call([sys.executable, '-B', '-m', 'tools.recomp', *args], cwd=root))
