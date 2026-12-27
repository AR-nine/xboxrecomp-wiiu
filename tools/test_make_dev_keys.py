#!/usr/bin/env python3
"""Standard-library regression tests for the test-only XRK1 generator."""
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import make_dev_keys as keys

HERE = Path(__file__).resolve().parent


def read_records(blob):
    magic, count = struct.unpack_from("<4sI", blob)
    if magic != b"XRK1":
        raise ValueError("wrong magic")
    result = {}
    pos = 8
    for _ in range(count):
        ordinal, size = struct.unpack_from("<HH", blob, pos)
        pos += 4
        if ordinal in result or pos + size > len(blob):
            raise ValueError("invalid record")
        result[ordinal] = blob[pos:pos + size]
        pos += size
    if pos != len(blob):
        raise ValueError("trailing data")
    return result


class DevKeyTests(unittest.TestCase):
    def test_rsa_contract_vector(self):
        fixture = (HERE.parent / "xboxrecomp-wiiu-core/tests/import_contract.c").read_text()
        def vector(name):
            match = re.search(r"\b" + name + r"\[\d+\]\s*=\s*\{([^}]+)\}", fixture)
            return bytes(int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]{2}", match.group(1)))
        public = keys.test_public_key()
        self.assertEqual(len(public), 284)
        self.assertEqual(struct.unpack_from("<4sIIII", public), (b"RSA1", 264, 2048, 255, 65537))
        self.assertEqual(public[20:276], vector("rsa_mod"))
        self.assertEqual(public[276:], bytes(8))
        modulus = int.from_bytes(public[20:276], "little")
        self.assertEqual(modulus.bit_length(), 2048)
        self.assertEqual(modulus & 1, 1)
        signature = int.from_bytes(vector("rsa_sig"), "little")
        digest = vector("rsa_hash")
        digest_info = bytes.fromhex("3021300906052b0e03021a05000414") + digest
        expected = b"\x00\x01" + b"\xff" * (253 - len(digest_info)) + b"\x00" + digest_info
        recovered = pow(signature, 65537, modulus).to_bytes(256, "big")
        self.assertEqual(recovered, expected)
        self.assertNotEqual(pow(signature ^ 1, 65537, modulus).to_bytes(256, "big"), expected)

    def test_bad_public_records(self):
        public = keys.test_public_key()
        for offset in (0, 4, 8, 12, 16, 20, 275, 283):
            broken = bytearray(public)
            broken[offset] ^= 0x80 if offset == 275 else 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                keys.encode_records([(355, broken)])
        with self.assertRaises(ValueError):
            keys.encode_records([(355, public), (355, public)])
        with self.assertRaises(ValueError):
            keys.encode_records([(355, public[:-1])])

    def test_cli_file_and_overwrite(self):
        with tempfile.TemporaryDirectory() as temp:
            output = Path(temp) / "keys.bin"
            cmd = [sys.executable, str(HERE / "make_dev_keys.py"), str(output)]
            subprocess.run(cmd, check=True, capture_output=True)
            first = output.read_bytes()
            self.assertEqual(len(first), 636)
            records = read_records(first)
            self.assertEqual({k: len(v) for k, v in records.items()}, dict(keys.DEV_RECORDS))
            self.assertTrue(all(any(v) for v in records.values()))
            self.assertEqual(records[355], keys.test_public_key())
            self.assertNotEqual(subprocess.run(cmd, capture_output=True).returncode, 0)
            self.assertEqual(output.read_bytes(), first)
            subprocess.run(cmd + ["--force"], check=True, capture_output=True)
            second = read_records(output.read_bytes())
            self.assertEqual(second[355], records[355])
            self.assertNotEqual(second[321], records[321])


if __name__ == "__main__":
    unittest.main()
