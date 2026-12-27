#!/usr/bin/env python3
"""Create XRK1 test-only records for independently authored homebrew.

Five records contain new random development bytes; the sixth is the fixed
synthetic RSA public key from the independent crypto contract. Neither real
console keys nor a private RSA key are included. Not a signature bypass.
Output is never overwritten unless --force is explicit.
"""
import argparse
import os
import secrets
import struct
from pathlib import Path

# The RSA modulus is the little-endian public test vector in
# tests/import_contract.c (rsa_mod). Its matching test signature is already
# verified by XcVerifyPKCS1Signature. No private key is needed or shipped.
DEV_RECORDS = ((321, 16), (323, 16), (325, 16), (353, 16), (354, 256), (355, 284))
RSA_HEADER = struct.pack("<4sIIII", b"RSA1", 264, 2048, 255, 65537)
RSA_TEST_MODULUS = bytes.fromhex(
    "89f076f5331e93b309766aca30fcc5489d77689584418a1583008b5f6eab0a89"
    "dc176c2f26849998446d94b6625f70cc8562f803adac8802f1d4737cad97528d"
    "261c37df50dd4c7b37f2afd66530c9bb3c70d6edf197f49884aca0113cb8b65d"
    "adba9df8a43377728d76190b104a81d90eb77358cdeb139beee317ff92d2a1ec"
    "1239e696ea6e76fea2e9baab422dc8aca949c762904ba5195332fc210fe28e55"
    "cda75c4152b43e854ea923d7e74d6c877928b3cb6b20532456cdaa145822e3c8"
    "b9ebb0782f0e5a29f89f65384dc44c13c6f2875ebe69f58196b1ab7955f83c11"
    "22ca90649b381f578253eb4875618667076f00d4536781e64c85ca4289f63ad1"
)


def test_public_key():
    """Return the 284-byte Xbox-format public-only synthetic RSA fixture."""
    return RSA_HEADER + RSA_TEST_MODULUS + bytes(8)


def valid_rsa_record(payload):
    return (len(payload) == 284 and payload[:20] == RSA_HEADER
            and payload[20] & 1 and payload[275] & 0x80
            and payload[276:] == bytes(8))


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
        if ordinal == 355 and not valid_rsa_record(payload):
            raise ValueError("invalid RSA1 development public key record")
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
    payload = encode_records(
        (ordinal, test_public_key() if ordinal == 355 else nonzero_random(size))
        for ordinal, size in DEV_RECORDS
    )
    flags = os.O_WRONLY | os.O_CREAT | (os.O_TRUNC if args.force else os.O_EXCL)
    flags |= getattr(os, "O_BINARY", 0)
    try:
        fd = os.open(args.output, flags, 0o600)
        with os.fdopen(fd, "wb") as stream:
            stream.write(payload)
    except OSError as exc:
        parser.exit(1, f"Unable to write output: {exc}\n")
    print(f"Wrote {len(DEV_RECORDS)} development records ({len(payload)} bytes). "
          "Synthetic public key only; no real console or private-key data.")


if __name__ == "__main__":
    main()
