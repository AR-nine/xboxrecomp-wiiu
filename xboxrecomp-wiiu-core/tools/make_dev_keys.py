#!/usr/bin/env python3
"""Create XRK1 test-only records for independently authored homebrew.

These are new random development secrets, not console keys, not a signature
bypass, and not a valid Xbox certificate/public-key pair. No public-key record
is fabricated. Output is never overwritten unless --force is explicit.
"""
import argparse
import os
import secrets
import struct
from pathlib import Path

# These symmetric/opaque slots accept raw bytes. 355 requires an actual
# public key structure and is deliberately omitted from generated fixtures.
DEV_RECORDS = ((321, 16), (323, 16), (325, 16), (353, 16), (354, 256))


def encode_records(records):
    records = tuple(records)
    if not 1 <= len(records) <= 6:
        raise ValueError("invalid XRK1 record count")
    allowed = dict(DEV_RECORDS)
    seen = set()
    parts = [struct.pack("<4sI", b"XRK1", len(records))]
    for ordinal, payload in records:
        if ordinal in seen or allowed.get(ordinal) != len(payload) or not any(payload):
            raise ValueError("invalid development record")
        seen.add(ordinal)
        parts.extend((struct.pack("<HH", ordinal, len(payload)), payload))
    return b"".join(parts)


def nonzero_random(size):
    while True:
        value = secrets.token_bytes(size)
        if any(value):
            return value


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="explicit new keys.bin path")
    parser.add_argument("--force", action="store_true", help="overwrite an existing file")
    args = parser.parse_args(argv)
    payload = encode_records((ordinal, nonzero_random(size)) for ordinal, size in DEV_RECORDS)
    flags = os.O_WRONLY | os.O_CREAT | (os.O_TRUNC if args.force else os.O_EXCL)
    flags |= getattr(os, "O_BINARY", 0)
    try:
        fd = os.open(args.output, flags, 0o600)
        with os.fdopen(fd, "wb") as stream:
            stream.write(payload)
    except OSError as exc:
        parser.exit(1, f"Unable to write output: {exc}\n")
    print(f"Wrote {len(DEV_RECORDS)} development records ({len(payload)} bytes). "
          "No real console or public-key data included.")


if __name__ == "__main__":
    main()
