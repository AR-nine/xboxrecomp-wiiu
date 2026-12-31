"""Receive Wii U telemetry only. No remote commands or replies."""
import argparse
import ipaddress
import socket
import time
from pathlib import Path

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("bind", type=ipaddress.IPv4Address)
    parser.add_argument("--output", type=Path, default=Path("xr-lan.log"))
    parser.add_argument("--seconds", type=int, default=0)
    parser.add_argument("--echo", action="store_true",
                        help="Print live status to a non-blocking terminal only")
    args = parser.parse_args()
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind((str(args.bind), 44052))
        sock.settimeout(1)
        print(f"Listening on {args.bind}:44052 -> {args.output.resolve()}", flush=True)
        start = time.monotonic()
        expected = None
        peer = None
        partial = b""
        with args.output.open("a", encoding="utf-8", buffering=1) as log:
            while not args.seconds or time.monotonic() - start < args.seconds:
                try:
                    data, (addr, _) = sock.recvfrom(2048)
                except socket.timeout:
                    continue
                fields = data.split(b" ", 2)
                if len(fields) != 3 or fields[0] != b"XR1" or not fields[1].isdigit() or len(fields[1]) > 10:
                    continue
                if peer is None:
                    peer = addr
                    if args.echo:
                        print(f"Source {peer}", flush=True)
                if addr != peer:
                    continue
                seq = int(fields[1])
                if seq != expected:
                    partial = b""
                    print(f"receiver={peer} time={time.time():.3f} expected={expected} received={seq}", file=log)
                expected = seq + 1
                partial += fields[2]
                if len(partial) > 10240:
                    partial = b""
                    continue
                if partial.endswith(b"\n"):
                    line = partial.decode("utf-8", "replace").rstrip()
                    print(line, file=log)
                    if args.echo and line.startswith(("telemetry=lan_alive ", "error=", "telemetry=mem_fault ")):
                        print(ascii(line) if not line.isprintable() else line, flush=True)
                    partial = b""

if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
