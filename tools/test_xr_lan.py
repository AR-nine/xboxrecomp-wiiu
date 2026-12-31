"""Exercise the real receiver loop without network or console access."""
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import xr_lan


class ReceiverTest(unittest.TestCase):
    def test_long_session(self):
        peer = ("10.0.0.1", 1234)
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "receiver.log"
            packets = [(f"XR1 {i} telemetry=lan_alive presented={i}\n".encode(), peer)
                       for i in range(1501)]
            with patch("sys.argv", ["xr_lan", "127.0.0.1", "--output", str(log)]), \
                    patch.object(xr_lan.socket, "socket") as socket, \
                    patch("sys.stdout") as console:
                socket.return_value.__enter__.return_value.recvfrom.side_effect = packets + [KeyboardInterrupt]
                with self.assertRaises(KeyboardInterrupt):
                    xr_lan.main()
                self.assertEqual(console.flush.call_count, 1)  # startup only
            lines = log.read_text().splitlines()
            self.assertEqual(len(lines), 1502)
            self.assertEqual(lines[-1], "telemetry=lan_alive presented=1500")


if __name__ == "__main__":
    unittest.main()
